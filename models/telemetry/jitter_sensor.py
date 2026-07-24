#!/usr/bin/env python3
"""Sensor por jitter: la Pi reconoce su estado de carga SOLO por como le tiembla
el pulso -la distribucion de latencia de sus propias inferencias-, sin leer una
sola linea de /proc (imposible de falsear).

Lee las latencias e2e capturadas bajo cargas etiquetadas (jitter-capture.sh),
trocea cada tanda en ventanas de N muestras consecutivas, hace un histograma de
cada ventana (la "huella de jitter") y entrena un clasificador. Si separa las
cargas muy por encima del azar, la tesis de Beta 2 -"el tail es informacion"- se
cobra: el ruido del planificador ES una senal legible.
"""

import argparse
import glob
import os

import numpy as np
import torch
import torch.nn as nn

# Bins log-espaciados: el jitter vive en la cola, no en el p50.
BIN_EDGES = np.geomspace(300.0, 30000.0, 25)  # us


def load_windows(path, win):
    lat = np.loadtxt(path)
    lat = lat[np.isfinite(lat)]
    n = len(lat) // win
    feats = []
    for i in range(n):
        w = lat[i * win:(i + 1) * win]
        h, _ = np.histogram(w, bins=BIN_EDGES)
        feats.append(h / max(h.sum(), 1))  # normalizado
    return np.array(feats, dtype=np.float32)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default="/tmp")
    ap.add_argument("--window", type=int, default=250)
    ap.add_argument("--epochs", type=int, default=200)
    args = ap.parse_args()

    files = sorted(glob.glob(os.path.join(args.dir, "lat_*.txt")))
    if not files:
        raise SystemExit("no hay /tmp/lat_*.txt; corre scripts/jitter-capture.sh primero")

    X, y, names = [], [], []
    for cls, f in enumerate(files):
        name = os.path.basename(f)[4:-4]
        w = load_windows(f, args.window)
        names.append(name)
        X.append(w)
        y.append(np.full(len(w), cls))
        print(f"  {name}: {len(w)} ventanas de {args.window} muestras")
    X = np.concatenate(X)
    y = np.concatenate(y)
    K = len(names)

    rng = np.random.default_rng(0)
    idx = rng.permutation(len(y))
    X, y = X[idx], y[idx]
    ntr = int(0.7 * len(y))
    Xtr, ytr, Xte, yte = X[:ntr], y[:ntr], X[ntr:], y[ntr:]

    torch.manual_seed(0)
    model = nn.Sequential(nn.Linear(X.shape[1], 32), nn.ReLU(), nn.Linear(32, K))
    opt = torch.optim.Adam(model.parameters(), lr=0.01)
    lossf = nn.CrossEntropyLoss()
    Xt, yt = torch.from_numpy(Xtr), torch.from_numpy(ytr)
    for _ in range(args.epochs):
        opt.zero_grad()
        loss = lossf(model(Xt), yt)
        loss.backward()
        opt.step()

    with torch.no_grad():
        pred = model(torch.from_numpy(Xte)).argmax(1).numpy()
    acc = float((pred == yte).mean())
    conf = np.zeros((K, K), dtype=int)
    for t, p in zip(yte, pred):
        conf[t, p] += 1

    print(f"\nclasificador por jitter: precision {acc:.1%}  (azar {1.0/K:.1%})")
    print("confusion (fila=verdad, col=predicho):")
    print("           " + " ".join(f"{n[:6]:>6}" for n in names))
    for i, n in enumerate(names):
        print(f"  {n:9} " + " ".join(f"{conf[i, j]:>6}" for j in range(K)))
    print(f"\n{'La Pi se SIENTE por su jitter.' if acc > 1.5/K else 'Separacion debil.'}")


if __name__ == "__main__":
    main()
