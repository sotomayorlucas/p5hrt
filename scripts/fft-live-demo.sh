#!/usr/bin/env bash
# Demo del espectro en vivo: induce una carga de CPU periodica a ~1 Hz y captura
# el espectro que la NPU calcula de la feature cpu_busy. Debe encenderse una
# linea espectral cerca de 1 Hz (bin ~6-7). Pausa el soak para liberar el Hailo.
set -u
cd "$(dirname "$0")/.."
HEF=models/telemetry/fft_conv.hef
PROBE=./build/tools/fft-probe/fft-probe

echo "pausando el soak para liberar el Hailo..."
sudo systemctl stop homepulse p5hrtd; sleep 1

# Generador de carga a 1 Hz: 0.4 s de CPU quemada + 0.6 s de reposo = periodo 1 s.
( for _ in $(seq 1 25); do timeout 0.4 bash -c 'while :; do :; done'; sleep 0.6; done ) &
LOADPID=$!

echo "capturando espectro en vivo (~20 s, feature cpu_busy)..."
timeout 20 "$PROBE" --hef "$HEF" --solo --live --feature 0 </dev/null 2>/dev/null >/tmp/fft-live.raw || true

kill "$LOADPID" 2>/dev/null; pkill -P "$LOADPID" 2>/dev/null
echo "reanudando el soak..."
sudo systemctl start p5hrtd; sleep 1; sudo systemctl start homepulse

echo
echo "=== ultimo frame del espectro en vivo (con carga a 1 Hz) ==="
awk 'BEGIN{RS="\033\\[H"}{last=$0}END{printf "%s",last}' /tmp/fft-live.raw | sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g'
