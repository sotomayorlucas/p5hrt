#!/usr/bin/env bash
# Prueba del marcado de falsos positivos: genera un registro, marca un evento
# como falso positivo y comprueba que el volcado lo anota.
set -u
cd "$(dirname "$0")/.."

DAEMON=./build/apps/daemon/p5hrtd
HP=./build/apps/homepulse/homepulse
SOCK=/tmp/p5hrt-hp-mark.sock
LOG=/tmp/p5hrt-hp-mark.eventlog

pkill -f "$DAEMON" 2>/dev/null
sleep 1
rm -f "$SOCK" "$LOG" "$LOG.corr"

stdbuf -oL "$DAEMON" --socket "$SOCK" --models models/telemetry >/tmp/hp-mark-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done

timeout 8 "$HP" --socket "$SOCK" --model telemetry-v1 --stress --duration 6 \
    --log-path "$LOG" --log-capacity 4096 >/dev/null 2>&1

echo "=== volcado antes de marcar ==="
"$HP" --dump-log "$LOG" 2>&1 | sed -n '1,4p'

echo
echo "=== marcar el evento 3 como falso positivo (correcto: reposo) ==="
"$HP" --mark "$LOG" --event 3 --correct reposo 2>&1

echo
echo "=== error esperado: estado inexistente ==="
"$HP" --mark "$LOG" --event 3 --correct noexiste 2>&1; echo "rc=$?"

echo
echo "=== volcado despues de marcar (evento 3 anotado) ==="
"$HP" --dump-log "$LOG" 2>&1 | sed -n '1,6p'

kill "$DPID" 2>/dev/null
wait "$DPID" 2>/dev/null
