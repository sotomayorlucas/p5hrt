#!/usr/bin/env python3
"""Paso 0 de la línea de predicción: ¿es predecible la telemetría real?

Antes de compilar nada para el NPU, mide si un modelo aprendido le gana a los
predictores ingenuos sobre los datos reales capturados (real.p5ds).

- Reconstruye las series continuas: las ventanas de real.p5ds se solapan con
  paso 1 y forman un tramo continuo por modo.
- Split TEMPORAL dentro de cada tramo (70 % inicial entreno / 30 % final test,
  con un hueco de W+h muestras): un split aleatorio de ventanas solapadas
  filtraría el futuro al entreno.
- Listón honesto: el MEJOR ingenuo por feature (persistencia, media de la
  ventana, media de las últimas k), no sólo la persistencia.
- Además del MAE global, mide el MAE en los "cambios grandes" (top 10 % de
  |x(t+h) - x(t)|): es lo que le serviría al warden para anticiparse.
"""

import argparse
import numpy as np
import torch
import torch.nn as nn

import config
import dataset_io

W = config.WINDOW_SAMPLES
F = config.FEATURE_COUNT


def segments(path):
    """Series continuas [T, F] normalizadas, una por tramo de ventanas solapadas."""
    X, y, _ = dataset_io.read_dataset(path)
    scale = np.asarray(config.FEATURE_SCALE, dtype=np.float32)
    X = np.clip(X * scale, 0.0, 1.0)
    def shift(i):
        """Muestras que avanzó la ventana i respecto a la i-1 (1 = contigua); los
        huecos chicos (el grabador perdió alguna ventana bajo carga) se toleran."""
        if y[i] != y[i - 1]:
            return None
        for s in range(1, 9):
            if np.allclose(X[i, :W - s], X[i - 1, s:]):
                return s
        return None

    segs, series = [], [X[0]]
    for i in range(1, len(X) + 1):
        s = shift(i) if i < len(X) else None
        if s is None:
            segs.append((int(y[i - 1]), np.concatenate(series, axis=0)))
            if i < len(X):
                series = [X[i]]
        else:
            series.append(X[i, W - s:])
    return segs


def load_episodes(path, n_samples):
    """Log de capture-natural.sh -> eventos en índice de muestra de la serie.

    La serie empieza ~en la marca 'start' y termina en 'stop'; la tasa real de
    muestreo se infiere de ambas (no se asume 10 Hz exactos)."""
    rows = [ln.split() for ln in open(path) if ln.strip()]
    t0 = float(next(r[0] for r in rows if r[1] == "start"))
    t1 = float(next(r[0] for r in rows if r[1] == "stop"))
    rate = n_samples / (t1 - t0)
    onsets, spans, open_ = [], [], {}
    for r in rows:
        i = int(round((float(r[0]) - t0) * rate))
        if r[1] == "cron":
            onsets.append((i, "cron"))
        elif r[1].startswith("ep_") and r[2] == "begin":
            onsets.append((i, r[1][3:]))
            open_[r[1]] = i
        elif r[1].startswith("ep_") and r[2] == "end" and r[1] in open_:
            spans.append((open_.pop(r[1]), i, r[1][3:]))
    return onsets, spans, rate


def categorize(t_origin, h, onsets, spans):
    """Qué le pedimos al predictor en cada par de test."""
    cats = []
    for t in t_origin:
        tgt = t + h - 1
        c = next((f"anticipar {k}" for i, k in onsets if t <= i <= tgt), None)
        if c is None:
            c = next((f"dentro {k}" for a, b, k in spans if a < t and tgt <= b), "reposo")
        cats.append(c)
    return np.array(cats)


def make_pairs(series, h, lo, hi):
    """Pares (pasado [W,F], futuro [F]) con origen t en [lo, hi)."""
    xs, ys = [], []
    for t in range(max(lo, W), min(hi, len(series) - h + 1)):
        xs.append(series[t - W:t])
        ys.append(series[t + h - 1])
    return xs, ys


class Forecaster(nn.Module):
    """CNN pequeña conv-only (compilable al Hailo). Predice el residuo respecto a
    la media de la ventana: así "no aprender nada" equivale al mejor ingenuo, no a
    la persistencia (la v1, con L1 sobre el delta al último valor, colapsaba ahí)."""

    def __init__(self):
        super().__init__()
        self.net = nn.Sequential(
            nn.Conv2d(1, 8, (5, 1), padding=(2, 0)), nn.ReLU(),
            nn.Conv2d(8, 16, (5, 1), stride=(2, 1), padding=(2, 0)), nn.ReLU(),
            nn.Conv2d(16, 16, (5, 1), stride=(2, 1), padding=(2, 0)), nn.ReLU(),
            nn.Conv2d(16, 16, (W // 4, 1)),  # colapsa el tiempo -> [N,16,1,F]
        )
        self.mix = nn.Linear(16 * F, F)  # mezcla entre features (precursores)
        nn.init.zeros_(self.mix.weight)
        nn.init.zeros_(self.mix.bias)

    def forward(self, x):  # x [N, W, F] -> [N, F]
        z = self.net(x[:, None]).flatten(1)
        return x.mean(dim=1) + self.mix(z)


def fit_cnn(Xt, Yt, Xs, Ys, epochs, seed):
    """MSE con parada temprana sobre (Xs, Ys), el final del tramo de entreno."""
    torch.manual_seed(seed)
    m = Forecaster()
    opt = torch.optim.Adam(m.parameters(), lr=2e-3)
    Xt, Yt = torch.from_numpy(Xt), torch.from_numpy(Yt)
    Xs, Ys = torch.from_numpy(Xs), torch.from_numpy(Ys)
    best, best_state, bad = float("inf"), None, 0
    for _ in range(epochs):
        m.train()
        perm = torch.randperm(len(Xt))
        for i in range(0, len(Xt), 256):
            b = perm[i:i + 256]
            loss = ((m(Xt[b]) - Yt[b]) ** 2).mean()
            opt.zero_grad()
            loss.backward()
            opt.step()
        m.eval()
        with torch.no_grad():
            v = (m(Xs) - Ys).abs().mean().item()
        if v < best:
            best, best_state, bad = v, {k: t.clone() for k, t in m.state_dict().items()}, 0
        else:
            bad += 1
            if bad >= 5:
                break
    m.load_state_dict(best_state)
    return m


def ridge(Xt, Yt, Xs, Ys, Xv):
    """Ridge lineal sobre la ventana aplanada (residuo a la media de la ventana);
    lambda elegido en (Xs, Ys)."""
    def design(X):
        return np.hstack([X.reshape(len(X), -1), np.ones((len(X), 1), np.float32)])
    A, D = design(Xt), Yt - Xt.mean(axis=1)
    AtA, AtD = A.T @ A, A.T @ D
    best = None
    for lam in [0.1, 1, 10, 100, 1000]:
        w = np.linalg.solve(AtA + lam * np.eye(A.shape[1]), AtD)
        err = np.abs(Xs.mean(axis=1) + design(Xs) @ w - Ys).mean()
        if best is None or err < best[0]:
            best = (err, lam, w)
    return Xv.mean(axis=1) + design(Xv) @ best[2], best[1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dataset", default="real.p5ds")
    ap.add_argument("--horizons", default="10,30,50", help="en muestras (10 Hz)")
    ap.add_argument("--train-frac", type=float, default=0.7)
    ap.add_argument("--epochs", type=int, default=40)
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--episodes", default="", help="log de capture-natural.sh")
    args = ap.parse_args()

    segs = segments(args.dataset)
    print(f"{len(segs)} tramos continuos: "
          + ", ".join(f"{config.STATE_NAMES[l]}={len(s)}" for l, s in segs))
    active = [f for f in range(F)
              if max(np.std(s[:, f]) for _, s in segs) > 1e-4]
    print("features con variación:", ", ".join(config.FEATURE_NAMES[f] for f in active))

    for h in [int(v) for v in args.horizons.split(",")]:
        Xt, Yt, Xs, Ys, Xv, Yv, tv = [], [], [], [], [], [], []
        for _, s in segs:
            cut = int(len(s) * args.train_frac)
            sel = int(cut * 0.85)                        # selección de hiperparámetros
            a, b = make_pairs(s, h, 0, sel - h)
            Xt += a; Yt += b
            a, b = make_pairs(s, h, sel + W + h, cut - h)
            Xs += a; Ys += b
            lo = max(cut + W + h, W)                     # hueco: nada del test en entreno
            a, b = make_pairs(s, h, lo, len(s))
            Xv += a; Yv += b
            tv += list(range(lo, lo + len(a)))           # índice de origen t de cada par
        Xt, Yt = np.array(Xt, np.float32), np.array(Yt, np.float32)
        Xs, Ys = np.array(Xs, np.float32), np.array(Ys, np.float32)
        Xv, Yv = np.array(Xv, np.float32), np.array(Yv, np.float32)
        tv = np.array(tv)

        # Predictores ingenuos; k para "media de las últimas k" se elige en ENTRENO.
        def last_k(X, k): return X[:, -k:].mean(axis=1)
        ks = [1, 4, 16, 64]
        k_best = np.array([ks[int(np.argmin([np.abs(last_k(Xt, k)[:, f] - Yt[:, f]).mean()
                                             for k in ks]))] for f in range(F)])
        naive = np.stack([last_k(Xv, k_best[f])[:, f] for f in range(F)], axis=1)
        persist = Xv[:, -1]

        pred_ridge, lam = ridge(Xt, Yt, Xs, Ys, Xv)
        cnn = fit_cnn(Xt, Yt, Xs, Ys, args.epochs, args.seed)
        with torch.no_grad():
            pred_cnn = cnn(torch.from_numpy(Xv)).numpy()

        # Híbrido: por feature, el modelo sólo donde le ganó al ingenuo en la
        # porción de SELECCIÓN (no en test): evita que meta ruido en las casi
        # constantes (tcp_conn, net_*) donde el ingenuo ya acierta.
        with torch.no_grad():
            sel_cnn = cnn(torch.from_numpy(Xs)).numpy()
        sel_naive = np.stack([last_k(Xs, k_best[f])[:, f] for f in range(F)], axis=1)
        use = np.abs(sel_cnn - Ys).mean(axis=0) < np.abs(sel_naive - Ys).mean(axis=0)
        pred_hyb = np.where(use[None, :], pred_cnn, naive)
        print("híbrido usa la CNN en:", ", ".join(config.FEATURE_NAMES[f] for f in range(F) if use[f]) or "ninguna")

        jump = np.abs(Yv - persist)
        big = jump >= np.quantile(jump[:, active], 0.9)

        def mae(p, mask=None):
            e = np.abs(p - Yv)[:, active]
            return e.mean() if mask is None else e[mask[:, active]].mean()

        print(f"\n== horizonte {h / 10:.0f} s  (train {len(Xt)} / test {len(Xv)}) ==")
        print(f"{'predictor':<22}{'MAE':>9}{'MAE cambios':>13}{'skill vs ingenuo':>18}")
        base, base_big = mae(naive), mae(naive, big)
        for name, p in [("persistencia", persist), ("mejor ingenuo/feature", naive),
                        (f"ridge (lambda={lam:g})", pred_ridge), ("CNN", pred_cnn),
                        ("híbrido", pred_hyb)]:
            print(f"{name:<22}{mae(p):>9.4f}{mae(p, big):>13.4f}"
                  f"{100 * (1 - mae(p) / base):>+16.1f} %")
        if args.episodes and len(segs) == 1:
            onsets, spans, rate = load_episodes(args.episodes, len(segs[0][1]))
            cats = categorize(tv, h, onsets, spans)
            print(f"por tipo de evento (tasa real {rate:.2f} Hz; MAE, skill CNN/ridge vs ingenuo):")
            for c in sorted(set(cats)):
                m = cats == c
                e = lambda p: np.abs(p - Yv)[m][:, active].mean()
                print(f"  {c:<22} n={m.sum():>5}  ingenuo={e(naive):.4f}  "
                      f"ridge={100 * (1 - e(pred_ridge) / e(naive)):+6.1f} %  "
                      f"CNN={100 * (1 - e(pred_cnn) / e(naive)):+6.1f} %  "
                      f"híbrido={100 * (1 - e(pred_hyb) / e(naive)):+6.1f} %")
        print("por feature (MAE CNN / mejor ingenuo):")
        print("  " + "  ".join(
            f"{config.FEATURE_NAMES[f]}={np.abs(pred_cnn - Yv)[:, f].mean() / max(np.abs(naive - Yv)[:, f].mean(), 1e-9):.2f}"
            for f in active))


if __name__ == "__main__":
    main()
