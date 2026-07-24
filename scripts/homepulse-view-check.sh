#!/usr/bin/env bash
# Prueba de la vista viva: con el daemon y un clasificador escribiendo un
# registro, se abre --view y se captura un refresco. Valida que compone la linea
# temporal con las metricas del runtime.
set -u
cd "$(dirname "$0")/.."

DAEMON=./build/apps/daemon/p5hrtd
HP=./build/apps/homepulse/homepulse
SOCK=/tmp/p5hrt-hp-view.sock
LOG=/tmp/p5hrt-hp-view.eventlog

pkill -f "$DAEMON" 2>/dev/null
sleep 1
rm -f "$SOCK" "$LOG" "$LOG.corr"

stdbuf -oL "$DAEMON" --socket "$SOCK" --models models/telemetry >/tmp/hp-view-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done

# Clasificador en segundo plano llenando el registro.
"$HP" --socket "$SOCK" --model telemetry-v1 --stress --duration 8 \
    --log-path "$LOG" --log-capacity 4096 >/dev/null 2>&1 &
CPID=$!
sleep 3
# Marcar un evento para que la vista muestre una correccion.
"$HP" --mark "$LOG" --event 2 --correct reposo >/dev/null 2>&1 || true

echo "=== vista viva (un refresco, ~1.5 s) ==="
timeout 1.5 "$HP" --view "$LOG" --socket "$SOCK" --refresh-ms 1000 2>&1 | head -30

wait "$CPID" 2>/dev/null
kill "$DPID" 2>/dev/null
wait "$DPID" 2>/dev/null
