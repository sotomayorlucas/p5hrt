#!/usr/bin/env python3
"""Genera un dataset sintético etiquetado por heurística, en unidades crudas.

Es el bootstrap de la canalización (opción b): no pretende precisión de
producción, sino datos separables para probar de punta a punta
entrenar -> cuantizar -> HEF -> desplegar. Cada estado tiene un perfil de niveles
de feature en crudo (CPU alta y forks en compilación, red alta en transferencia,
muchas conexiones en escaneo, iowait alto en carga de disco, todo bajo en
reposo). El modelo termina en global-average-pool, así que lo que separa las
clases es el nivel medio de cada feature: basta con muestras iid por ventana.

Se sustituye por captura real (`homepulse --record`) cuando el pipeline esté
validado; el formato .p5ds es el mismo.
"""

import argparse
import numpy as np

import config
import dataset_io

F = config.FEATURE_COUNT
IDX = {name: i for i, name in enumerate(config.FEATURE_NAMES)}

# Baseline de reposo (unidades crudas), y overrides por estado.
BASELINE = {
    "cpu_busy": 5, "cpu_user": 3, "cpu_system": 2, "cpu_iowait": 1,
    "load1": 0.3, "mem_used": 30,
    "disk_read": 1e5, "disk_write": 1e5, "net_rx": 1e4, "net_tx": 1e4,
    "proc_count": 220, "fork_rate": 5, "ctxt_rate": 2000, "procs_running": 1,
    "tcp_conn": 50, "thermal": 48,
}

OVERRIDES = {
    "reposo": {},
    "compilacion": {"cpu_busy": 90, "cpu_user": 70, "cpu_system": 20, "load1": 6,
                    "fork_rate": 300, "ctxt_rate": 6e4, "procs_running": 8,
                    "proc_count": 320, "mem_used": 60, "thermal": 72},
    "descarga": {"net_rx": 8e7, "disk_write": 2e7, "tcp_conn": 120, "cpu_busy": 20,
                 "cpu_system": 12, "thermal": 56},
    "actualizacion": {"disk_write": 5e7, "disk_read": 2e7, "net_rx": 3e7, "fork_rate": 120,
                      "proc_count": 330, "cpu_busy": 45, "cpu_iowait": 12, "thermal": 62},
    "transferencia": {"net_tx": 8e7, "net_rx": 1e7, "cpu_busy": 25, "cpu_system": 14,
                      "tcp_conn": 60, "thermal": 56},
    "escaneo": {"tcp_conn": 1500, "net_tx": 5e6, "net_rx": 5e6, "cpu_busy": 30,
                "proc_count": 270, "fork_rate": 40, "thermal": 55},
    "carga_intensiva": {"cpu_iowait": 45, "disk_read": 8e7, "disk_write": 5e7, "load1": 5,
                        "cpu_busy": 55, "cpu_system": 25, "thermal": 66},
    "desconocido": {},  # ruido difuso, ver abajo
}


def mean_vector(state):
    m = np.zeros(F, dtype=np.float64)
    prof = dict(BASELINE)
    prof.update(OVERRIDES[state])
    for name, value in prof.items():
        m[IDX[name]] = value
    return m


def generate(per_class, seed):
    rng = np.random.default_rng(seed)
    windows = []
    labels = []
    for cls, state in enumerate(config.STATE_NAMES):
        mean = mean_vector(state)
        # Desviación: 15 % del nivel con un suelo, para que sea ruidoso pero
        # separable. 'desconocido' es difuso: media a medio rango y mucha std.
        if state == "desconocido":
            hi = mean_vector("carga_intensiva")  # una cota alta plausible por feature
            mean = hi * 0.5
            std = hi * 0.5 + 1.0
        else:
            std = np.abs(mean) * 0.15 + 1e-3
        for _ in range(per_class):
            # [W, F] muestras iid alrededor del perfil, recortadas a >= 0.
            w = rng.normal(mean, std, size=(config.WINDOW_SAMPLES, F))
            w = np.clip(w, 0.0, None)
            windows.append(w.astype(np.float32))
            labels.append(cls)
    X = np.stack(windows)
    y = np.array(labels, dtype=np.int32)
    # Barajar para que el escritor no deje las clases en bloques.
    order = rng.permutation(len(y))
    return X[order], y[order]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="synthetic.p5ds")
    ap.add_argument("--per-class", type=int, default=2000)
    ap.add_argument("--seed", type=int, default=0)
    args = ap.parse_args()

    X, y = generate(args.per_class, args.seed)
    dataset_io.write_dataset(args.out, X, y, config.CLASSES)
    print(f"escrito {args.out}: {len(y)} ventanas, {args.per_class} por clase, "
          f"forma {X.shape[1]}x{X.shape[2]}")


if __name__ == "__main__":
    main()
