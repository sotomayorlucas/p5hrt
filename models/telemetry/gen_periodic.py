#!/usr/bin/env python3
"""Dataset sintetico CON estructura temporal, para probar el injerto espectral.

El generador de bootstrap (gen_synthetic.py) produce muestras iid por ventana:
espectro plano, y el clasificador -que colapsa a la media por el GAP- ya lo
separa casi perfecto. Ahi la rama espectral no tiene nada que ganar.

La telemetria real NO es iid: una compilacion pulsa la CPU al ritmo de sus pasos,
una descarga late con la ventana TCP, un escaneo barre conexiones periodicamente.
Aqui se modela eso -firmas temporales por estado- y, para que el test sea justo,
se anade JITTER DE DC por ventana en las features dinamicas: el NIVEL medio se
vuelve poco fiable (varia ventana a ventana) y lo que separa de forma estable los
pares confundibles es la DINAMICA (bursty vs steady), o sea la FRECUENCIA. Asi el
clasificador de medias pierde pie justo donde el espectro de la NPU lo recupera.
"""

import argparse
import numpy as np

import config
import dataset_io
import gen_synthetic as gs

F = config.FEATURE_COUNT
IDX = {n: i for i, n in enumerate(config.FEATURE_NAMES)}
FS = 10.0
W = config.WINDOW_SAMPLES

# Firma temporal por estado: (feature, frecuencia Hz, amplitud cruda, forma).
# 'pulse' = tren de pulsos gaussianos estrechos (rico en armonicos, como rafagas
# de trabajo); 'sine' = oscilacion suave (como una ventana de control).
SIG = {
    "compilacion":   [("cpu_busy", 1.2, 30, "pulse"), ("fork_rate", 1.2, 180, "pulse"),
                      ("ctxt_rate", 1.2, 3e4, "pulse")],
    "descarga":      [("net_rx", 0.35, 4e7, "sine"), ("cpu_busy", 0.35, 12, "sine")],
    "actualizacion": [("disk_write", 0.8, 3e7, "pulse"), ("disk_read", 0.8, 1e7, "pulse")],
    "escaneo":       [("tcp_conn", 2.2, 700, "sine"), ("net_tx", 2.2, 3e6, "sine")],
    # reposo / transferencia / carga_intensiva / desconocido: SIN firma (steady).
    # Son los contrapuntos: mismo tipo de recurso que un par periodico pero plano.
}

# Features cuya MEDIA hacemos poco fiable con un offset de DC aleatorio por
# ventana. Son justo las que definen los pares confundibles: asi el nivel deja de
# discriminar y la frecuencia pasa a ser la senal estable.
JITTER = {"cpu_busy": 22.0, "net_rx": 3.0e7, "disk_write": 2.0e7, "tcp_conn": 450.0}

# Par degenerado en NIVEL: 'transferencia' toma el MISMO perfil de medias que
# 'descarga' (identicas en las 16 features), asi que la rama temporal -que ve la
# media- no puede separarlas por construccion. Lo unico que las distingue es la
# DINAMICA: descarga late (firma periodica en net_rx/cpu), transferencia es un
# flujo estable (sin firma). Solo el espectro de la NPU las separa. Es el caso de
# produccion realista donde el injerto paga: mismo recurso, distinta cadencia.
LEVEL_ALIAS = {"transferencia": "descarga"}


def pulse_train(t, f0, amp, rng):
    period = 1.0 / f0
    phase = rng.uniform(0, period)
    centers = np.arange(-period, t[-1] + period, period) + phase
    s = np.zeros_like(t)
    for c in centers:
        s += amp * np.exp(-0.5 * ((t - c) / 0.22) ** 2)  # pulsos estrechos
    return s


def generate(per_class, seed):
    rng = np.random.default_rng(seed)
    t = np.arange(W) / FS
    windows, labels = [], []
    for cls, state in enumerate(config.STATE_NAMES):
        # El nivel puede venir de otro estado (par degenerado): misma media,
        # distinta firma temporal -> solo el espectro separa.
        mean = gs.mean_vector(LEVEL_ALIAS.get(state, state))
        std = np.abs(mean) * 0.15 + 1e-3
        if state == "desconocido":
            hi = gs.mean_vector("carga_intensiva")
            mean = hi * 0.5
            std = hi * 0.5 + 1.0
        for _ in range(per_class):
            w = rng.normal(mean, std, size=(W, F)).astype(np.float64)
            # DC jitter por ventana: nivel poco fiable en las features dinamicas.
            for feat, amp in JITTER.items():
                w[:, IDX[feat]] += rng.uniform(-amp, amp)
            # Firma temporal del estado (lo que el espectro SI ve).
            for feat, f0, amp, kind in SIG.get(state, []):
                j = IDX[feat]
                if kind == "sine":
                    w[:, j] += amp * np.sin(2 * np.pi * f0 * t + rng.uniform(0, 2 * np.pi))
                else:
                    w[:, j] += pulse_train(t, f0, amp, rng)
            windows.append(np.clip(w, 0.0, None).astype(np.float32))
            labels.append(cls)
    X = np.stack(windows)
    y = np.array(labels, dtype=np.int32)
    order = rng.permutation(len(y))
    return X[order], y[order]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="periodic.p5ds")
    ap.add_argument("--per-class", type=int, default=2500)
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()
    X, y = generate(args.per_class, args.seed)
    dataset_io.write_dataset(args.out, X, y, config.CLASSES)
    print(f"escrito {args.out}: {len(y)} ventanas, {args.per_class}/clase, forma {X.shape[1]}x{X.shape[2]}")
    print(f"firmas temporales: {', '.join(SIG.keys())}")
    print(f"DC jitter (media poco fiable) en: {', '.join(JITTER.keys())}")


if __name__ == "__main__":
    main()
