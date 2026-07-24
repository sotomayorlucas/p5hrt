#!/usr/bin/env python3
"""Injerto espectral: clasificador de dos ramas (tiempo + espectro de la NPU).

Rama T (tiempo): la red conv actual sobre la ventana cruda [1,1,W,F] -> GAP.
Rama S (espectro): una conv-DFT CONGELADA (los mismos pesos verificados de
fft_conv.py) proyecta el eje temporal a 2*BINS coeficientes re/im por feature;
encima, dos Conv1x1+ReLU APRENDIDAS aproximan una energia espectral invariante a
fase (ReLU(re)+ReLU(-re)+... ~ |.|), evitando el sqrt que el Hailo no compila.
Ambas ramas -> GAP -> concat -> head 1x1. Solo Conv/ReLU/ReduceMean/Concat, que
el Dataflow Compiler traduce sin sorpresas: un unico HEF, una unica pasada.

Entrena las dos configuraciones (solo-tiempo vs dual) sobre el mismo dataset con
estructura temporal y compara. Exporta el dual a ONNX + calib.npy.
"""

import argparse
import numpy as np
import torch
import torch.nn as nn

import config
import dataset_io
import fft_conv
from train import normalize

BINS = fft_conv.BINS  # 33


class DualNet(nn.Module):
    def __init__(self, classes, spectral=True):
        super().__init__()
        self.spectral = spectral
        self.relu = nn.ReLU()
        # Rama temporal (identica a TelemetryNet).
        self.conv1 = nn.Conv2d(1, 8, 3, padding=1)
        self.conv2 = nn.Conv2d(8, 16, 3, stride=2, padding=1)
        self.conv3 = nn.Conv2d(16, 32, 3, stride=2, padding=1)
        head_in = 32
        if spectral:
            # Conv-DFT congelada: 1 -> 2*BINS, kernel (W,1). Pesos = los de fft_conv.
            self.dft = nn.Conv2d(1, 2 * BINS, (config.WINDOW_SAMPLES, 1), bias=False)
            with torch.no_grad():
                self.dft.weight.copy_(torch.from_numpy(fft_conv.dft_conv_weights()))
            self.dft.weight.requires_grad_(False)
            # Cabeza espectral aprendida (1x1 sobre los 66 canales re/im).
            self.sconv1 = nn.Conv2d(2 * BINS, 48, 1)
            self.sconv2 = nn.Conv2d(48, 32, 1)
            head_in += 32
        self.head = nn.Conv2d(head_in, classes, 1)

    def forward(self, x):
        t = self.relu(self.conv1(x))
        t = self.relu(self.conv2(t))
        t = self.relu(self.conv3(t))
        t = torch.mean(t, dim=(2, 3), keepdim=True)          # [N,32,1,1]
        if self.spectral:
            s = self.dft(x)                                   # [N,2*BINS,1,F]
            s = self.relu(self.sconv1(s))
            s = self.relu(self.sconv2(s))                     # [N,32,1,F]
            s = torch.mean(s, dim=(2, 3), keepdim=True)       # [N,32,1,1]
            t = torch.cat([t, s], dim=1)                      # [N,64,1,1]
        return self.head(t)                                   # [N,classes,1,1]


def run(Xt, yt, Xv, yv, spectral, epochs, batch, lr, seed):
    torch.manual_seed(seed)
    model = DualNet(config.CLASSES, spectral=spectral)
    params = [p for p in model.parameters() if p.requires_grad]
    opt = torch.optim.Adam(params, lr=lr)
    lossf = nn.CrossEntropyLoss()
    Xt_t, yt_t = torch.from_numpy(Xt), torch.from_numpy(yt)
    Xv_t, yv_t = torch.from_numpy(Xv), torch.from_numpy(yv)
    for ep in range(epochs):
        model.train()
        perm = torch.randperm(len(yt_t))
        for i in range(0, len(perm), batch):
            idx = perm[i:i + batch]
            opt.zero_grad()
            lossf(model(Xt_t[idx]).flatten(1), yt_t[idx]).backward()
            opt.step()
    model.eval()
    with torch.no_grad():
        pred = model(Xv_t).flatten(1).argmax(1).numpy()
    acc = float((pred == yv).mean())
    conf = np.zeros((config.CLASSES, config.CLASSES), dtype=int)
    for a, b in zip(yv, pred):
        conf[a, b] += 1
    return model, acc, conf


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dataset", default="periodic.p5ds")
    ap.add_argument("--onnx", default="telemetry_dual.onnx")
    ap.add_argument("--calib", default="calib_dual.npy")
    ap.add_argument("--epochs", type=int, default=40)
    ap.add_argument("--batch", type=int, default=256)
    ap.add_argument("--lr", type=float, default=1e-3)
    ap.add_argument("--seed", type=int, default=0)
    args = ap.parse_args()

    X_raw, y, classes = dataset_io.read_dataset(args.dataset)
    assert classes == config.CLASSES
    X = normalize(X_raw)
    y = y.astype(np.int64)
    rng = np.random.default_rng(args.seed)
    order = rng.permutation(len(y))
    X, y = X[order], y[order]
    nval = int(0.2 * len(y))
    Xv, yv, Xt, yt = X[:nval], y[:nval], X[nval:], y[nval:]
    print(f"dataset {args.dataset}: {len(y)} ejemplos, train {len(yt)} / val {len(yv)}\n")

    _, acc_t, conf_t = run(Xt, yt, Xv, yv, False, args.epochs, args.batch, args.lr, args.seed)
    model_s, acc_s, conf_s = run(Xt, yt, Xv, yv, True, args.epochs, args.batch, args.lr, args.seed)

    names = [n[:5] for n in config.STATE_NAMES]
    print(f"  {'SOLO TIEMPO (lo actual)':<26} precision {acc_t:.1%}")
    print(f"  {'DUAL tiempo+espectro NPU':<26} precision {acc_s:.1%}")
    print(f"  {'lift':<26} {acc_s - acc_t:+.1%}\n")

    # Donde el espectro paga: errores que la rama temporal comete y la dual arregla.
    err_t = conf_t.sum() - np.trace(conf_t)
    err_s = conf_s.sum() - np.trace(conf_s)
    print(f"  errores en validacion: solo-tiempo {err_t}  ->  dual {err_s}  "
          f"({100*(err_t-err_s)/max(err_t,1):.0f}% menos)\n")
    print("  confusiones que la rama espectral corrige (verdad->predicho, solo-tiempo):")
    diff = conf_t - conf_s
    pairs = [(i, j, conf_t[i, j], conf_s[i, j]) for i in range(classes) for j in range(classes)
             if i != j and conf_t[i, j] - conf_s[i, j] >= 3]
    for i, j, a, b in sorted(pairs, key=lambda p: p[3] - p[2])[:6]:
        print(f"    {config.STATE_NAMES[i]:14s} -> {config.STATE_NAMES[j]:14s}: {a:3d} -> {b:3d}")

    # Exportar el dual.
    model_s.eval()
    dummy = torch.zeros(1, 1, config.WINDOW_SAMPLES, config.FEATURE_COUNT)
    torch.onnx.export(model_s, dummy, args.onnx, input_names=["input"],
                      output_names=["output"], opset_version=13, dynamo=False)
    print(f"\nexportado {args.onnx}")
    k = min(256, len(Xv))
    calib = Xv[:k].transpose(0, 2, 3, 1)  # NCHW -> NHWC
    np.save(args.calib, calib.astype(np.float32))
    print(f"guardado {args.calib}: {calib.shape}")


if __name__ == "__main__":
    main()
