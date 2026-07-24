#!/usr/bin/env bash
# Prueba en vivo de p5hrt-top: daemon + homepulse (carga + eventos) + el monitor.
# Captura ~2.5 s de frames y muestra el ultimo, con ANSI limpio para leerlo.
set -u
cd "$(dirname "$0")/.."
DAEMON=./build/apps/daemon/p5hrtd
HP=./build/apps/homepulse/homepulse
TOP=./build/tools/p5hrt-top/p5hrt-top
SOCK=/tmp/p5hrt-toptest.sock
LOG=/tmp/p5hrt-toptest.eventlog

pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK" "$LOG" "$LOG.corr"
"$DAEMON" --socket "$SOCK" --models models/telemetry >/tmp/toptest-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
# homepulse en estres: genera carga (metricas) y eventos en el registro.
timeout 6 "$HP" --socket "$SOCK" --model telemetry-v1 --stress --duration 5 --log-path "$LOG" >/dev/null 2>&1 &
sleep 2
# p5hrt-top piped (no-TTY -> duerme y renderiza). Capturar ~2.5s.
timeout 2.5 "$TOP" --socket "$SOCK" --log "$LOG" --interval-ms 400 >/tmp/toptest-frames.raw 2>&1 </dev/null || true

echo "=== ultimo frame de p5hrt-top (ANSI limpio) ==="
# Tomar el contenido tras el ultimo 'ir a inicio' (ESC[H) y limpiar escapes.
awk 'BEGIN{RS="\033\\[H"} {last=$0} END{printf "%s", last}' /tmp/toptest-frames.raw \
    | sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g'

kill $DPID 2>/dev/null; wait $DPID 2>/dev/null
