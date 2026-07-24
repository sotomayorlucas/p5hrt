#!/usr/bin/env python3
"""Entrena el clasificador de telemetría y exporta a ONNX.

Lee un dataset .p5ds (sintético o capturado en la Pi), normaliza cada feature con
FEATURE_SCALE recortando a [0,1] -la MISMA representación que el runtime cuantiza
y da al modelo-, entrena una red convolucional con la arquitectura del HEF actual
(solo cambian los pesos, no la forma ni el coste) y exporta telemetry.onnx.

También guarda calib.npy: una muestra de entradas en [0,1] (NHWC) para calibrar
la cuantización en el Dataflow Compiler, en vez de ruido aleatorio.
"""

import argparse
import numpy as np
import torch
import torch.nn as nn

import config
import dataset_io


class TelemetryNet(nn.Module):
    """Igual que build_onnx.py: conv-only, termina en global-average-pool + 1x1.

    Entrada [N,1,W,F] -> [N, CLASSES, 1, 1]. Sin capas densas, para que el DFC lo
    mapee limpio y el coste en el Hailo sea el mismo que el placeholder actual.
    """

    def __init__(self, classes):
        super().__init__()
        self.conv1 = nn.Conv2d(1, 8, 3, padding=1)
        self.conv2 = nn.Conv2d(8, 16, 3, stride=2, padding=1)
        self.conv3 = nn.Conv2d(16, 32, 3, stride=2, padding=1)
        self.head = nn.Conv2d(32, classes, 1)
        self.relu = nn.ReLU()

    def forward(self, x):
        x = self.relu(self.conv1(x))
        x = self.relu(self.conv2(x))
        x = self.relu(self.conv3(x))
        x = torch.mean(x, dim=(2, 3), keepdim=True)  # global average pool
        return self.head(x)  # [N, classes, 1, 1]


def normalize(X_raw):
    """[N,W,F] crudo -> [N,1,W,F] en [0,1], como en el runtime."""
    scale = np.asarray(config.FEATURE_SCALE, dtype=np.float32)
    X = np.clip(X_raw * scale, 0.0, 1.0).astype(np.float32)
    return X[:, None, :, :]  # NCHW: canal 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dataset", default="synthetic.p5ds")
    ap.add_argument("--onnx", default="telemetry.onnx")
    ap.add_argument("--calib", default="calib.npy")
    ap.add_argument("--epochs", type=int, default=30)
    ap.add_argument("--batch", type=int, default=256)
    ap.add_argument("--lr", type=float, default=1e-3)
    ap.add_argument("--val-frac", type=float, default=0.2)
    ap.add_argument("--seed", type=int, default=0)
    args = ap.parse_args()

    torch.manual_seed(args.seed)
    rng = np.random.default_rng(args.seed)

    X_raw, y, classes = dataset_io.read_dataset(args.dataset)
    assert classes == config.CLASSES
    X = normalize(X_raw)
    y = y.astype(np.int64)

    # Partición entrenamiento/validación.
    order = rng.permutation(len(y))
    X, y = X[order], y[order]
    n_val = int(len(y) * args.val_frac)
    Xv, yv = X[:n_val], y[:n_val]
    Xt, yt = X[n_val:], y[n_val:]
    print(f"dataset {args.dataset}: {len(y)} ejemplos, {classes} clases, "
          f"train {len(yt)} / val {len(yv)}")

    device = torch.device("cpu")
    model = TelemetryNet(classes).to(device)
    opt = torch.optim.Adam(model.parameters(), lr=args.lr)
    loss_fn = nn.CrossEntropyLoss()

    Xt_t = torch.from_numpy(Xt)
    yt_t = torch.from_numpy(yt)
    Xv_t = torch.from_numpy(Xv)
    yv_t = torch.from_numpy(yv)

    for epoch in range(args.epochs):
        model.train()
        perm = torch.randperm(len(yt_t))
        total = 0.0
        for i in range(0, len(perm), args.batch):
            idx = perm[i:i + args.batch]
            xb = Xt_t[idx]
            yb = yt_t[idx]
            opt.zero_grad()
            out = model(xb).flatten(1)  # [B, classes]
            loss = loss_fn(out, yb)
            loss.backward()
            opt.step()
            total += float(loss.detach()) * len(idx)
        model.eval()
        with torch.no_grad():
            pred = model(Xv_t).flatten(1).argmax(1)
            acc = float((pred == yv_t).float().mean())
        if epoch % 5 == 0 or epoch == args.epochs - 1:
            print(f"  epoch {epoch:3d}  loss {total / len(yt):.4f}  val_acc {acc:.3f}")

    # Matriz de confusión en validación.
    with torch.no_grad():
        pred = model(Xv_t).flatten(1).argmax(1).numpy()
    conf = np.zeros((classes, classes), dtype=np.int64)
    for t, p in zip(yv, pred):
        conf[t, p] += 1
    print("confusión (fila=verdad, col=predicho):")
    for c in range(classes):
        print(f"  {config.STATE_NAMES[c]:15s} " + " ".join(f"{conf[c, j]:4d}" for j in range(classes)))
    print(f"val_acc final {float((pred == yv).mean()):.3f}")

    # Exportar ONNX con lote 1 y forma fija [1,1,W,F], salida [1,classes,1,1].
    model.eval()
    dummy = torch.zeros(1, 1, config.WINDOW_SAMPLES, config.FEATURE_COUNT)
    # Exportador clásico (dynamo=False): produce un grafo ONNX tradicional
    # (Conv + ReduceMean + Conv) que el Dataflow Compiler traduce sin sorpresas.
    # La salida se llama "output" para casar con compile_hef.py.
    torch.onnx.export(model, dummy, args.onnx, input_names=["input"],
                      output_names=["output"], opset_version=13, dynamo=False)
    print(f"exportado {args.onnx}")

    # Calibración para el DFC: muestra de entradas en [0,1], en NHWC [K,W,F,1].
    k = min(256, len(Xv))
    calib = Xv[:k].transpose(0, 2, 3, 1)  # NCHW -> NHWC
    np.save(args.calib, calib.astype(np.float32))
    print(f"guardado {args.calib}: {calib.shape}")


if __name__ == "__main__":
    main()
