#!/usr/bin/env bash
# Prueba end-to-end del registro de eventos: HomePulse clasifica escribiendo un
# log, y luego se vuelca. Valida escritura, supervivencia a reinicio (segundo
# arranque reusa el fichero) y el volcado.
set -u
cd "$(dirname "$0")/.."

DAEMON=./build/apps/daemon/p5hrtd
HP=./build/apps/homepulse/homepulse
SOCK=/tmp/p5hrt-hp-evt.sock
LOG=/tmp/p5hrt-homepulse.eventlog

pkill -f "$DAEMON" 2>/dev/null
sleep 1
rm -f "$SOCK" "$LOG"

stdbuf -oL "$DAEMON" --socket "$SOCK" --models models/telemetry >/tmp/hp-evt-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done

echo "=== arranque 1: clasifica ~6 s en estres, registrando eventos ==="
timeout 8 "$HP" --socket "$SOCK" --model telemetry-v1 --stress --duration 6 \
    --log-path "$LOG" --log-capacity 4096 2>&1 | grep -E "registro de eventos|estado="

echo
echo "=== arranque 2: reusa el mismo log (sobrevive a 'reinicio') ==="
timeout 5 "$HP" --socket "$SOCK" --model telemetry-v1 --stress --duration 3 \
    --log-path "$LOG" --log-capacity 4096 2>&1 | grep -E "registro de eventos"

echo
echo "=== volcado del registro (ultimas lineas) ==="
"$HP" --dump-log "$LOG" 2>&1 | head -1
"$HP" --dump-log "$LOG" 2>&1 | tail -8

kill "$DPID" 2>/dev/null
wait "$DPID" 2>/dev/null
