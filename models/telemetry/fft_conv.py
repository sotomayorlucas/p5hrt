#!/usr/bin/env python3
"""FFT-como-Conv: una DFT es una proyeccion lineal sobre bases seno/coseno, o
sea EXACTAMENTE una convolucion. Aqui se hornea una base DFT de 64 puntos en los
pesos de una conv y se exporta a ONNX, para que el motor de conv del Hailo -al
99.5% ocioso- calcule el espectro de periodicidad de las 16 senales de telemetria
de una sola pasada, sin DSP en el host.

Mapeo: la ventana es [1,1,64,16] (64 timesteps x 16 features). Una Conv2d con
kernel (64,1) proyecta el eje temporal completo sobre 2*BINS canales de salida
(BINS cosenos + BINS senos), independiente por feature (kernel de ancho 1). La
salida [1,2*BINS,1,16] son las partes real e imaginaria de la DFT por feature; la
magnitud (sqrt(re^2+im^2)) es un paso trivial en el host.

A 10 Hz, una ventana de 64 muestras = 6.4 s: bins de 0 a 5 Hz (Nyquist), con
resolucion 10/64 = 0.156 Hz por bin. Ve periodicidades rapidas (flushes de disco,
oscilaciones de ~0.5-5 Hz); las lentas (cron a 1/min) caen bajo el primer bin.
"""

import numpy as np
import torch
import torch.nn as nn

import config

W = config.WINDOW_SAMPLES   # 64 timesteps
F = config.FEATURE_COUNT    # 16 features
BINS = W // 2 + 1           # 33 bins de una rfft de 64 puntos


def dft_conv_weights():
    """Pesos [2*BINS, 1, W, 1]: primeros BINS = coseno (real), resto = seno (imag)."""
    t = np.arange(W)
    k = np.arange(BINS)
    ang = 2.0 * np.pi * np.outer(k, t) / W          # [BINS, W]
    cos = np.cos(ang)
    sin = -np.sin(ang)                               # convencion e^{-i...}
    w = np.zeros((2 * BINS, 1, W, 1), dtype=np.float32)
    w[:BINS, 0, :, 0] = cos
    w[BINS:, 0, :, 0] = sin
    return w


def build_onnx(path="fft_conv.onnx"):
    model = nn.Conv2d(1, 2 * BINS, (W, 1), bias=False)
    with torch.no_grad():
        model.weight.copy_(torch.from_numpy(dft_conv_weights()))
    model.eval()
    dummy = torch.zeros(1, 1, W, F)
    torch.onnx.export(model, dummy, path, input_names=["input"], output_names=["output"],
                      opset_version=13, dynamo=False)
    return path


def spectrum_from_conv(out):
    """out [2*BINS, F] -> magnitud [BINS, F]."""
    re = out[:BINS]
    im = out[BINS:]
    return np.sqrt(re * re + im * im)


def main():
    import onnxruntime as ort

    path = build_onnx()
    sess = ort.InferenceSession(path, providers=["CPUExecutionProvider"])
    iname = sess.get_inputs()[0].name

    # 1) Verificacion contra numpy: una DFT-conv debe igualar a np.fft.rfft.
    rng = np.random.default_rng(0)
    x = rng.random((W, F)).astype(np.float32)
    out = sess.run(None, {iname: x[None, None]})[0][0, :, 0, :]  # [2*BINS, F]
    mag_conv = spectrum_from_conv(out)
    mag_np = np.abs(np.fft.rfft(x, axis=0))                       # [BINS, F]
    err = np.abs(mag_conv - mag_np).max()
    print(f"[verificacion] max error conv-vs-numpy.rfft: {err:.2e}  (BINS={BINS}, {W}x{F})")
    print(f"               una FFT ES una conv: {'OK' if err < 1e-2 else 'FALLA'}")

    # 2) Demo: inyectar una oscilacion conocida en una feature y ver la linea.
    freqs_hz = np.arange(BINS) * (10.0 / W)  # bins -> Hz (muestreo 10 Hz)
    t = np.arange(W)
    for target_hz in (0.47, 1.09, 2.34):
        bin_k = int(round(target_hz / (10.0 / W)))
        sig = np.zeros((W, F), dtype=np.float32)
        sig[:, 5] = 0.5 + 0.4 * np.sin(2 * np.pi * target_hz * t / 10.0)  # feature 5
        out = sess.run(None, {iname: sig[None, None]})[0][0, :, 0, :]
        mag = spectrum_from_conv(out)[:, 5]
        peak = int(np.argmax(mag[1:]) + 1)  # ignorar DC
        print(f"[demo] senal {target_hz:.2f} Hz (bin {bin_k}) -> pico en bin {peak} "
              f"= {freqs_hz[peak]:.2f} Hz  {'OK' if peak == bin_k else '~'}")


if __name__ == "__main__":
    main()
