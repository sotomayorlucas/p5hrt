#!/usr/bin/env python3
"""Desbloqueo C: features espectrales de la NPU ociosa.

Tesis: dos estados pueden tener la MISMA media y la MISMA varianza por feature y
diferir solo en la FRECUENCIA de su dinamica. El clasificador de telemetria
termina en global-average-pool -> ve solo la media -> es estructuralmente ciego a
la periodicidad. La FFT (que la NPU calcula gratis, desbloqueo (2), y con la MISMA
conv verificada en fft_conv.py) expone esa frecuencia. Aqui se mide cuanto separa
cada representacion un panel de estados construido para ser indistinguible por
media y por varianza.

Montaje (a proposito, inatacable): 4 estados identicos en todo -mismo nivel base,
mismo ruido blanco, misma amplitud de oscilacion- salvo la frecuencia de una
oscilacion inyectada en cpu_busy. Por construccion:
  - un clasificador sobre MEDIAS        -> azar (25%): las medias son iguales.
  - un clasificador sobre MEDIA+VARIANZA -> azar: las varianzas tambien son iguales.
  - un clasificador sobre el ESPECTRO    -> ~100%: la frecuencia es la unica senal.
"""

import numpy as np
import torch
import torch.nn as nn

import config
import fft_conv

W = config.WINDOW_SAMPLES      # 64 timesteps
F = config.FEATURE_COUNT       # 16 features
FS_HZ = 10.0                   # muestreo de homepulse
BIN_HZ = FS_HZ / W             # 0.156 Hz por bin

# 4 estados que solo se distinguen por la frecuencia de la oscilacion en cpu_busy.
# Frecuencias elegidas para caer limpio en bins distintos (2, 6, 11, 17).
CPU = config.FEATURE_NAMES.index("cpu_busy")
STATES = [
    ("estable_ruido", 0.31),   # bin ~2   (poller lento)
    ("pulso_medio",   0.94),   # bin ~6   (heartbeat ~1 Hz)
    ("pulso_alto",    1.72),   # bin ~11  (flush periodico)
    ("pulso_rapido",  2.66),   # bin ~17  (oscilacion rapida de disco/scheduler)
]
BASE = 60.0        # nivel medio de cpu_busy (identico en las 4 clases)
AMP = 18.0         # amplitud de la oscilacion (identica -> misma varianza)
NOISE = 4.0        # ruido blanco (identico)


def make_windows(per_class, seed):
    rng = np.random.default_rng(seed)
    t = np.arange(W)
    X, y = [], []
    for cls, (_, hz) in enumerate(STATES):
        for _ in range(per_class):
            w = rng.normal(0.0, 1.0, size=(W, F)).astype(np.float32) * 0.5
            # cpu_busy: mismo nivel, misma amplitud, fase aleatoria, distinta frecuencia.
            phase = rng.uniform(0, 2 * np.pi)
            osc = AMP * np.sin(2 * np.pi * hz * t / FS_HZ + phase)
            w[:, CPU] = BASE + osc + rng.normal(0.0, NOISE, size=W)
            X.append(w)
            y.append(cls)
    X = np.stack(X)
    y = np.array(y, dtype=np.int64)
    order = rng.permutation(len(y))
    return X[order], y[order]


def spectra(X):
    """Aplica la conv-DFT horneada (identica a la que corre la NPU) y devuelve la
    magnitud por feature: [N, BINS*F]. Esto es exactamente output(NPU)."""
    w = torch.from_numpy(fft_conv.dft_conv_weights())        # [2*BINS,1,W,1]
    conv = nn.Conv2d(1, 2 * fft_conv.BINS, (W, 1), bias=False)
    with torch.no_grad():
        conv.weight.copy_(w)
    xb = torch.from_numpy(X)[:, None]                        # [N,1,W,F]
    with torch.no_grad():
        out = conv(xb)[:, :, 0, :].numpy()                   # [N,2*BINS,F]
    B = fft_conv.BINS
    re, im = out[:, :B], out[:, B:]                          # [N,BINS,F] cada uno
    mag = np.sqrt(re * re + im * im)                         # [N, BINS, F]
    return mag.reshape(len(X), -1).astype(np.float32)


def fit_eval(Xtr, ytr, Xte, yte, epochs=300, lr=0.01):
    torch.manual_seed(0)
    K = int(ytr.max()) + 1
    model = nn.Sequential(nn.Linear(Xtr.shape[1], 32), nn.ReLU(), nn.Linear(32, K))
    opt = torch.optim.Adam(model.parameters(), lr=lr)
    lossf = nn.CrossEntropyLoss()
    xt, yt = torch.from_numpy(Xtr), torch.from_numpy(ytr)
    for _ in range(epochs):
        opt.zero_grad()
        lossf(model(xt), yt).backward()
        opt.step()
    with torch.no_grad():
        pred = model(torch.from_numpy(Xte)).argmax(1).numpy()
    return float((pred == yte).mean())


def main():
    per_class = 1500
    X, y = make_windows(per_class, seed=0)
    ntr = int(0.7 * len(y))
    Xtr, ytr, Xte, yte = X[:ntr], y[:ntr], X[ntr:], y[ntr:]
    K = len(STATES)

    # Representacion 1: MEDIA por feature (exactamente lo que ve el GAP).
    mean_tr = Xtr.mean(axis=1)
    mean_te = Xte.mean(axis=1)

    # Representacion 2: MEDIA + DESVIACION por feature (le damos ventaja: varianza).
    mv_tr = np.concatenate([Xtr.mean(1), Xtr.std(1)], axis=1)
    mv_te = np.concatenate([Xte.mean(1), Xte.std(1)], axis=1)

    # Representacion 3: ESPECTRO de la NPU (conv-DFT verificada).
    spec_tr = spectra(Xtr)
    spec_te = spectra(Xte)

    print(f"panel: {K} estados, misma media (cpu_busy={BASE:.0f}) y misma varianza,")
    print(f"       distinta frecuencia: {', '.join(f'{n}={hz}Hz' for n, hz in STATES)}")
    print(f"       {per_class} ventanas/clase de {W}x{F}  (muestreo {FS_HZ:.0f} Hz)\n")

    acc_mean = fit_eval(mean_tr, ytr, mean_te, yte)
    acc_mv = fit_eval(mv_tr, ytr, mv_te, yte)
    acc_spec = fit_eval(spec_tr, ytr, spec_te, yte)

    print(f"  {'representacion':<28} {'dims':>5}   precision   vs azar {1.0/K:.0%}")
    print(f"  {'-'*28} {'-'*5}   ---------   ----------")
    print(f"  {'media/feature (=lo del GAP)':<28} {mean_tr.shape[1]:>5}   {acc_mean:>7.1%}    x{acc_mean*K:.2f}")
    print(f"  {'media + desviacion':<28} {mv_tr.shape[1]:>5}   {acc_mv:>7.1%}    x{acc_mv*K:.2f}")
    print(f"  {'espectro NPU (conv-DFT)':<28} {spec_tr.shape[1]:>5}   {acc_spec:>7.1%}    x{acc_spec*K:.2f}")
    print()
    if acc_mean < 0.4 and acc_spec > 0.9:
        print("  VEREDICTO: la media es ciega a la periodicidad; el espectro la LEE.")
        print("  El GAP no puede ver lo que la NPU ociosa calcula gratis. Injertar el")
        print("  espectro como features suma una dimension entera de informacion.")
    else:
        print(f"  (media {acc_mean:.1%}, espectro {acc_spec:.1%})")


if __name__ == "__main__":
    main()
