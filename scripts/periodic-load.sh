#!/usr/bin/env bash
# Carga de CPU PERIODICA, para demostrar que cron-watch la detecta como linea
# espectral en la NPU: una rafaga de 2 cores cada PERIOD segundos. Con PERIOD=12.8
# la firma cae en el bin 4 (0.078 Hz) de la FFT larga. Las rafagas se autoterminan
# con timeout (sin pkill, sin restos).
set -u
PERIOD="${1:-12.8}"
BURN="${2:-3}"
DUR="${3:-130}"
idle=$(awk "BEGIN{print $PERIOD-$BURN}")
end=$((SECONDS + DUR))
n=0
while [ "$SECONDS" -lt "$end" ]; do
    for _ in 1 2; do timeout "$BURN" bash -c 'while :; do :; done' & done
    wait
    n=$((n + 1))
    sleep "$idle"
done
echo "periodic-load: $n rafagas de ${BURN}s cada ${PERIOD}s"
