#!/usr/bin/env bash
# Corre en la NPU real los dos desbloqueos recien compilados:
#   (b) fft_long.hef  -> fft-probe --cron : resuelve cron/GC en silicio.
#   (a) telemetry_dual.hef -> classify-probe : la ganancia espectral sobrevive a int8.
# Construye los probes, pausa el soak para tener la NPU limpia, corre y reanuda.
set -u
cd "$(dirname "$0")/.."

echo "=== construyendo probes (fft-probe shape-aware + classify-probe) ==="
cmake --build build --target fft-probe classify-probe -j4 || { echo "fallo build"; exit 1; }

echo "=== pausando el soak para liberar la NPU ==="
sudo systemctl stop homepulse p5hrtd 2>/dev/null; sleep 1

echo
echo "########## (b) DETECCION DE CRON/GC EN LA NPU (ventana larga 512) ##########"
./build/tools/fft-probe/fft-probe --hef models/telemetry/fft_long.hef --cron --solo 2>/dev/null

echo
echo "########## (b') regresion: ventana corta 64 sigue verificando ##########"
./build/tools/fft-probe/fft-probe --hef models/telemetry/fft_conv.hef --verify --solo 2>/dev/null

echo
echo "########## (a) CLASIFICADOR DUAL EN LA NPU vs dataset etiquetado ##########"
./build/tools/classify-probe/classify-probe --hef models/telemetry/telemetry_dual.hef \
    --dataset models/telemetry/periodic.p5ds --limit 4000 --solo 2>/dev/null

echo
echo "=== reanudando el soak ==="
sudo systemctl start p5hrtd; sleep 1; sudo systemctl start homepulse
systemctl is-active p5hrtd homepulse | paste -sd' '
