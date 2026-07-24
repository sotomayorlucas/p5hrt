#!/usr/bin/env python3
"""Conv-DFT de ventana LARGA para detectar cron/GC en la NPU (desbloqueo D real).

Misma idea que fft_conv.py -una DFT es una convolucion- pero con ventana de 512
muestras (51.2 s a 10 Hz) en vez de 64. Eso baja la resolucion a 0.0195 Hz, y las
periodicidades lentas (cron a 0.033 Hz, GC a 0.083 Hz) caen en bins propios en vez
de colapsar bajo el primer bin de la ventana corta. Se exporta a ONNX para
compilar a HEF y correrlo en el Hailo: el analizador de espectro de baja frecuencia
lo hace el motor de conv ocioso, no el host.

Entrada [1,1,512,16] -> salida [1,2*BINS,1,16] (re/im por feature); la magnitud
(sqrt) es un paso trivial en el host, como en fft_conv.py.
"""

import argparse
import numpy as np
import torch
import torch.nn as nn

import config

FS = 10.0
F = config.FEATURE_COUNT


def dft_conv_weights(win, bins):
    """Pesos [2*bins,1,win,1] para SOLO los primeros 'bins' de la DFT (banda baja).
    Un espectro completo de 512 puntos son 257 bins (514 canales): demasiado grande
    para compilar/caber comodo. Para cron/GC solo importan las frecuencias bajas,
    asi que se hornean unicamente los 'bins' inferiores -analizador dirigido-."""
    t = np.arange(win)
    k = np.arange(bins)
    ang = 2.0 * np.pi * np.outer(k, t) / win
    w = np.zeros((2 * bins, 1, win, 1), dtype=np.float32)
    w[:bins, 0, :, 0] = np.cos(ang)
    w[bins:, 0, :, 0] = -np.sin(ang)
    return w


def build_onnx(win, decim, bins, path):
    """Diezmado + DFT corta. Un kernel de conv de 512 taps NO lo mapea el motor del
    Hailo (64 si). Para ver frecuencias bajas, la receta clasica es diezmar y luego
    una FFT corta: AvgPool(decim,1) reduce win -> win/decim muestras (efectivo
    FS/decim Hz), y una DFT-conv de win/decim taps saca la banda baja. La resolucion
    es FS/win igual que la DFT completa -la ventana temporal (win/FS s) no cambia-,
    y el mapeo bin->Hz es identico: bin k = k*FS/win."""
    win_dft = win // decim
    dft = nn.Conv2d(1, 2 * bins, (win_dft, 1), bias=False)
    with torch.no_grad():
        dft.weight.copy_(torch.from_numpy(dft_conv_weights(win_dft, bins)))
    model = nn.Sequential(nn.AvgPool2d((decim, 1), stride=(decim, 1)), dft)
    model.eval()
    dummy = torch.zeros(1, 1, win, F)
    torch.onnx.export(model, dummy, path, input_names=["input"], output_names=["output"],
                      opset_version=13, dynamo=False)
    return bins, win_dft


def make_calib(win, k, path, seed=0):
    """Ventanas [k,win,F,1] en ~[0,1] con contenido periodico de baja frecuencia y
    ruido, para fijar la escala de cuantizacion en un rango realista de telemetria."""
    rng = np.random.default_rng(seed)
    t = np.arange(win) / FS
    cal = np.zeros((k, win, F, 1), dtype=np.float32)
    for i in range(k):
        base = rng.uniform(0.1, 0.5, size=F)
        sig = np.tile(base, (win, 1))
        for j in range(F):
            hz = rng.uniform(0.02, 2.5)
            sig[:, j] += rng.uniform(0.05, 0.3) * np.sin(2 * np.pi * hz * t + rng.uniform(0, 6.28))
        sig += rng.normal(0, 0.03, size=(win, F))
        cal[i, :, :, 0] = np.clip(sig, 0.0, 1.0)
    np.save(path, cal)
    return cal.shape


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--win", type=int, default=512)
    ap.add_argument("--decim", type=int, default=8, help="diezmado antes de la DFT")
    ap.add_argument("--bins", type=int, default=24, help="solo la banda baja (0..bins)")
    ap.add_argument("--onnx", default="fft_long.onnx")
    ap.add_argument("--calib", default="calib_long.npy")
    args = ap.parse_args()
    bins, win_dft = build_onnx(args.win, args.decim, args.bins, args.onnx)
    shape = make_calib(args.win, 128, args.calib)
    top_hz = (bins - 1) * FS / args.win
    print(f"exportado {args.onnx}: entrada [1,1,{args.win},{F}] -> salida [1,{2*bins},1,{F}]")
    print(f"  diezmado x{args.decim} (efectivo {FS/args.decim:.2f} Hz) + DFT de {win_dft} taps")
    print(f"  resolucion {FS/args.win:.4f} Hz/bin, {bins} bins de 0 a {top_hz:.3f} Hz (banda baja)")
    print(f"guardado {args.calib}: {shape}")


if __name__ == "__main__":
    main()
