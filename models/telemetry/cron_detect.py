#!/usr/bin/env python3
"""Desbloqueo D: la Pi lee su propio calendario de cron/GC desde el ruido de CPU.

Eventos de fondo -un cron cada 30 s, un ciclo de GC cada 12 s, un flush de disco
periodico- dejan una firma PERIODICA en la telemetria. Pero viven en frecuencias
bajisimas: 1/30 s = 0.033 Hz. La ventana corta del clasificador (64 muestras a
10 Hz = 6.4 s, resolucion 0.156 Hz) los mete a todos bajo el primer bin: invisible.

La solucion es una FFT-como-conv de ventana LARGA. Con 512 muestras (51.2 s) la
resolucion baja a 0.0195 Hz y el pico del cron cae limpio en su bin. Es la misma
proyeccion DFT-como-conv de fft_conv.py, solo que con kernel (512,1): la NPU la
corre igual de gratis (desbloqueo (2): a 229x MACs la latencia apenas se mueve).

Aqui: se sintetiza una traza de CPU con cron+GC+flush enterrados en ruido, y se
muestra que (a) la ventana corta es ciega a ellos y (b) la larga los identifica a
la frecuencia exacta -sin leer crontab, solo escuchando el pulso del silicio-.
"""

import numpy as np

FS_HZ = 10.0   # muestreo de homepulse


def dft_weights(win, bins=None):
    """Base DFT-como-conv para ventana 'win': [2*bins, win]. Identica a
    fft_conv.dft_conv_weights pero parametrica en el ancho (aqui, larga)."""
    bins = bins or (win // 2 + 1)
    t = np.arange(win)
    k = np.arange(bins)
    ang = 2.0 * np.pi * np.outer(k, t) / win
    return np.cos(ang), -np.sin(ang)   # real, imag


def spectrum(sig, win):
    """Magnitud DFT de 'sig' (len==win) via la conv horneada = output(NPU)."""
    cos, sin = dft_weights(win)
    re = cos @ sig
    im = sin @ sig
    return np.sqrt(re * re + im * im)


def synth_trace(n, seed=0):
    """Traza de cpu_busy: baseline + cron(30s) + GC(12s) + flush(4s), en ruido."""
    rng = np.random.default_rng(seed)
    t = np.arange(n) / FS_HZ
    sig = 20.0 + rng.normal(0.0, 6.0, size=n)        # baseline ruidoso (SNR bajo)
    events = {
        "cron 30 s": (30.0, 8.0, 0.6),    # periodo, amplitud, ancho del pulso (s)
        "GC 12 s":   (12.0, 5.0, 0.4),
        "flush 4 s": (4.0, 4.0, 0.3),
    }
    for period, amp, width in events.values():
        # tren de pulsos gaussianos: firma realista de un evento breve y periodico.
        phase = rng.uniform(0, period)
        centers = np.arange(-period, t[-1] + period, period) + phase
        for c in centers:
            sig += amp * np.exp(-0.5 * ((t - c) / width) ** 2)
    return sig, {k: 1.0 / v[0] for k, v in events.items()}


def peaks(mag, win, k=4):
    """k picos mas altos (ignorando DC), como (Hz, magnitud)."""
    bin_hz = FS_HZ / win
    order = np.argsort(mag[1:])[::-1] + 1
    return [(order[i] * bin_hz, mag[order[i]]) for i in range(k)]


def main():
    N = 4096                      # ~6.8 min de traza a 10 Hz
    sig, truth = synth_trace(N)
    print("eventos enterrados en la traza de CPU (baseline 20, ruido std 6):")
    for name, hz in truth.items():
        print(f"    {name:10} = {hz:.4f} Hz")
    print()

    SHORT, LONG = 64, 512
    # promediar espectros de ventanas sucesivas (Bartlett) para bajar el ruido.
    def avg_spectrum(win):
        segs = [spectrum(sig[i:i + win], win) for i in range(0, N - win + 1, win)]
        return np.mean(segs, axis=0)

    for win, label in [(SHORT, "CORTA (clasificador)"), (LONG, "LARGA (detector cron)")]:
        mag = avg_spectrum(win)
        bin_hz = FS_HZ / win
        print(f"  ventana {label}: {win} muestras = {win/FS_HZ:.1f} s, "
              f"resolucion {bin_hz:.4f} Hz, primer bin util {bin_hz:.3f} Hz")
        for hz, m in peaks(mag, win, k=3):
            # a que evento (si alguno) corresponde este pico
            match = min(truth.items(), key=lambda kv: abs(kv[1] - hz))
            ok = abs(match[1] - hz) < bin_hz  # dentro de un bin del evento real
            tag = f"<- {match[0]} ({match[1]:.4f} Hz)" if ok else "(ruido / no resoluble)"
            print(f"      pico {hz:.4f} Hz  {tag}")
        print()

    # veredicto cuantitativo: la ventana larga resuelve el cron; la corta no.
    long_mag = avg_spectrum(LONG)
    cron_hz = truth["cron 30 s"]
    cron_bin = int(round(cron_hz / (FS_HZ / LONG)))
    detected = peaks(long_mag, LONG, k=3)
    got_cron = any(abs(hz - cron_hz) < FS_HZ / LONG for hz, _ in detected)
    short_first = FS_HZ / SHORT
    print(f"  VEREDICTO: cron a {cron_hz:.4f} Hz -> bin {cron_bin} de la ventana larga.")
    print(f"  La ventana corta no lo resuelve (su primer bin es {short_first:.3f} Hz,")
    print(f"  {short_first/cron_hz:.1f}x mas alto que el cron). La larga lo clava: "
          f"{'DETECTADO' if got_cron else 'no'}.")
    print("  La Pi 'oye' su crontab en el ruido de CPU, sin leer un solo fichero.")


if __name__ == "__main__":
    main()
