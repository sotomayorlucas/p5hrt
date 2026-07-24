#!/usr/bin/env bash
# Prueba de p5hrt-web: sirve el panel HTML y empuja SSE con datos reales.
set -u
cd "$(dirname "$0")/.."
DAEMON=./build/apps/daemon/p5hrtd
HP=./build/apps/homepulse/homepulse
WEB=./build/tools/p5hrt-web/p5hrt-web
SOCK=/tmp/p5hrt-webtest.sock
LOG=/tmp/p5hrt-webtest.eventlog
PORT=8091

pkill -f "$DAEMON" 2>/dev/null; pkill -f "$WEB" 2>/dev/null; sleep 1; rm -f "$SOCK" "$LOG" "$LOG.corr"
"$DAEMON" --socket "$SOCK" --models models/telemetry >/tmp/webtest-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
timeout 8 "$HP" --socket "$SOCK" --model telemetry-v1 --stress --duration 7 --log-path "$LOG" >/dev/null 2>&1 &
"$WEB" --port "$PORT" --bind 127.0.0.1 --socket "$SOCK" --log "$LOG" --interval-ms 300 >/tmp/webtest-web.log 2>&1 &
WPID=$!
sleep 2

echo "=== GET / (panel HTML) ==="
curl -s "http://127.0.0.1:$PORT/" -o /tmp/webtest.html
echo "bytes: $(wc -c < /tmp/webtest.html)   marcadores:"
grep -oE "P5HRT — panel|EventSource\(.?/events|<canvas id=\"chart\"" /tmp/webtest.html | sed 's/^/  /'

echo
echo "=== GET /events (SSE, ~1.5s) — primer JSON ==="
curl -s --max-time 1.5 "http://127.0.0.1:$PORT/events" 2>/dev/null | grep -m1 "^data:" | sed 's/^data: //' | head -c 700
echo
echo
echo "=== 404 para ruta desconocida ==="
curl -s -o /dev/null -w "  status=%{http_code}\n" "http://127.0.0.1:$PORT/nope"

kill "$WPID" "$DPID" 2>/dev/null; wait "$WPID" "$DPID" 2>/dev/null
