#!/usr/bin/env python3
"""Sprint 3 - carga nueva: autoencoder de telemetria para DETECCION DE ANOMALIAS.

El clasificador asigna un estado CONOCIDO (y una clase difusa 'desconocido' que es
un mal proxy). Un autoencoder hace algo distinto: aprende la variedad de la
telemetria NORMAL comprimiendola a un cuello de botella y reconstruyendola; lo que
no se parece a nada visto reconstruye MAL -> error alto = anomalia/novedad. Corre
en el NPU ocioso como un modelo mas (prioridad de fondo, para no tocar el path
latency-critico del clasificador, protegido por el sprint 1).

Arquitectura: cuello en CANALES, mismo spatial [64,16] en todo (sin up/down-sampling
-> nada de deconv/resize que compliquen el DFC): conv 1->8->4->2 (bottleneck) y de
vuelta 2->4->8->1. Solo Conv3x3+ReLU. La reconstruccion sale [1,1,64,16]; el score
de anomalia = MSE(entrada, reconstruccion) se calcula en el host (barato, sin sqrt
en el dispositivo). Entrena solo con estados benignos; se evalua que una anomalia
novel (combinacion extrema nunca vista) reconstruye mucho peor que lo normal.
"""

import argparse
import numpy as np
import torch
import torch.nn as nn

import config
import dataset_io
import gen_synthetic as gs
from train import normalize

W, F = config.WINDOW_SAMPLES, config.FEATURE_COUNT


class TeleAE(nn.Module):
    def __init__(self):
        super().__init__()
        self.relu = nn.ReLU()
        self.e1 = nn.Conv2d(1, 8, 3, padding=1)
        self.e2 = nn.Conv2d(8, 4, 3, padding=1)
        self.e3 = nn.Conv2d(4, 2, 3, padding=1)  # cuello: 2 canales
        self.d1 = nn.Conv2d(2, 4, 3, padding=1)
        self.d2 = nn.Conv2d(4, 8, 3, padding=1)
        self.d3 = nn.Conv2d(8, 1, 3, padding=1)  # reconstruccion (lineal)

    def forward(self, x):
        z = self.relu(self.e1(x))
        z = self.relu(self.e2(z))
        z = self.relu(self.e3(z))
        z = self.relu(self.d1(z))
        z = self.relu(self.d2(z))
        return self.d3(z)  # [N,1,W,F]


def benign_windows(per_class, seed):
    """Ventanas de los estados BENIGNOS (todos menos 'desconocido', el difuso)."""
    X, _ = gs.generate(per_class, seed)  # [N,W,F] crudo, mezcla de las 8 clases
    y = np.array([0], dtype=int)
    # gs.generate ya baraja; para excluir 'desconocido' regeneramos por estado.
    windows = []
    rng = np.random.default_rng(seed)
    for cls, state in enumerate(config.STATE_NAMES):
        if state == "desconocido":
            continue
        mean = gs.mean_vector(state)
        std = np.abs(mean) * 0.15 + 1e-3
        w = rng.normal(mean, std, size=(per_class, W, F))
        windows.append(np.clip(w, 0.0, None).astype(np.float32))
    Xr = np.concatenate(windows)
    return normalize(Xr)  # [N,1,W,F] en [0,1]


def anomalies(n, seed):
    """Ventanas ANOMALAS: combinaciones extremas nunca vistas en entrenamiento
    (todo saturado a la vez = 'todo en llamas'; un miner: CPU+red+temp maximas)."""
    rng = np.random.default_rng(seed)
    idx = {name: i for i, name in enumerate(config.FEATURE_NAMES)}
    out = []
    # tipo A: todas las features cerca del tope simultaneo (imposible en un estado real)
    a = rng.uniform(0.85, 1.0, size=(n, W, F)).astype(np.float32)
    out.append(a)
    # tipo B: 'miner' -> cpu_busy/user/system + net + thermal maximos juntos, resto bajo
    b = rng.uniform(0.0, 0.1, size=(n, W, F)).astype(np.float32)
    for f in ("cpu_busy", "cpu_user", "cpu_system", "net_tx", "net_rx", "thermal", "load1"):
        b[:, :, idx[f]] = rng.uniform(0.9, 1.0, size=(n, W))
    out.append(b)
    return np.concatenate(out)[:, None, :, :]  # [2n,1,W,F]


def mse_per_window(model, X):
    with torch.no_grad():
        rec = model(torch.from_numpy(X))
        err = ((rec - torch.from_numpy(X)) ** 2).mean(dim=(1, 2, 3))
    return err.numpy()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--onnx", default="telemetry_ae.onnx")
    ap.add_argument("--calib", default="calib_ae.npy")
    ap.add_argument("--epochs", type=int, default=60)
    ap.add_argument("--per-class", type=int, default=1500)
    ap.add_argument("--dataset", default="", help="si se da, entrena con ese .p5ds REAL (todas las"
                    " etiquetas cuentan como 'normal operativo'); si no, sintetico")
    args = ap.parse_args()

    torch.manual_seed(0)
    if args.dataset:
        X_raw, _y, _c = dataset_io.read_dataset(args.dataset)
        X = normalize(X_raw)  # el AE ignora la etiqueta: todo lo capturado es normal
        print(f"dataset REAL {args.dataset}: {len(X)} ventanas del dispositivo")
    else:
        X = benign_windows(args.per_class, seed=0)
    rng = np.random.default_rng(0)
    X = X[rng.permutation(len(X))]
    nval = int(0.2 * len(X))
    Xv, Xt = X[:nval], X[nval:]
    print(f"benignos: {len(X)} ventanas ({len(config.STATE_NAMES)-1} estados), "
          f"train {len(Xt)} / val {len(Xv)}")

    model = TeleAE()
    opt = torch.optim.Adam(model.parameters(), lr=1e-3)
    lossf = nn.MSELoss()
    Xt_t = torch.from_numpy(Xt)
    for ep in range(args.epochs):
        model.train()
        perm = torch.randperm(len(Xt_t))
        for i in range(0, len(perm), 256):
            xb = Xt_t[perm[i:i + 256]]
            opt.zero_grad()
            loss = lossf(model(xb), xb)
            loss.backward()
            opt.step()
        if ep % 15 == 0 or ep == args.epochs - 1:
            model.eval()
            with torch.no_grad():
                vl = lossf(model(torch.from_numpy(Xv)), torch.from_numpy(Xv)).item()
            print(f"  epoch {ep:3d}  val_mse {vl:.6f}")

    model.eval()
    normal_mse = mse_per_window(model, Xv)
    anom = anomalies(400, seed=1)
    anom_mse = mse_per_window(model, anom)
    thr = float(normal_mse.mean() + 4 * normal_mse.std())
    detected = float((anom_mse > thr).mean())
    print(f"\n  MSE normal (val):  media {normal_mse.mean():.5f}  p99 {np.percentile(normal_mse,99):.5f}")
    print(f"  MSE anomalo:       media {anom_mse.mean():.5f}  min {anom_mse.min():.5f}")
    print(f"  umbral (mu+4sigma): {thr:.5f}")
    print(f"  separacion: anomalo/normal = x{anom_mse.mean()/max(normal_mse.mean(),1e-9):.1f}")
    print(f"  anomalias detectadas sobre el umbral: {detected:.1%}")
    print(f"  {'AE separa novedad de lo normal.' if detected > 0.9 else 'separacion debil.'}")

    dummy = torch.zeros(1, 1, W, F)
    torch.onnx.export(model, dummy, args.onnx, input_names=["input"], output_names=["output"],
                      opset_version=13, dynamo=False)
    print(f"\nexportado {args.onnx}")
    k = min(256, len(Xv))
    np.save(args.calib, Xv[:k].transpose(0, 2, 3, 1).astype(np.float32))  # NCHW->NHWC
    print(f"guardado {args.calib}: umbral sugerido {thr:.5f}")


if __name__ == "__main__":
    main()
