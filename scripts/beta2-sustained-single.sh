#!/usr/bin/env bash
# Aisla el bug de churn de cualquier problema de --duration o de una sola sesion:
# UNA sesion, modo --frames (probado), carga larga. Muestrea RSS del daemon
# mientras corre. Si esto es estable, el problema es el churn de sesiones.
set -u
cd "$(dirname "$0")/.."
DAEMON=./build/apps/daemon/p5hrtd
CLIENT=./build/apps/client/p5hrt-bench-client
SOCK=/tmp/p5hrt-sust.sock
FRAMES="${FRAMES:-300000}"

gov=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
orig="$(cat "$gov" 2>/dev/null || echo ondemand)"
setgov() { for c in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo "$1" | sudo tee "$c" >/dev/null 2>&1; done; }
cleanup() { [ -n "${DPID:-}" ] && kill "$DPID" 2>/dev/null; wait "${DPID:-}" 2>/dev/null; setgov "$orig"; }
trap cleanup EXIT

setgov performance; sleep 0.5
pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK"
taskset -c 3 "$DAEMON" --socket "$SOCK" --models models/telemetry --affinity 3 >/tmp/sust-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
kill -0 "$DPID" 2>/dev/null || { echo "daemon no arranco"; cat /tmp/sust-daemon.log; exit 1; }

rss() { awk '/VmRSS/{print $2}' /proc/$DPID/status 2>/dev/null; }
echo "una sesion, --frames $FRAMES. RSS inicial: $(rss) kB"
taskset -c 2 "$CLIENT" --socket "$SOCK" --model telemetry-v1 --in-flight 1 \
    --frames "$FRAMES" --warmup 500 --spin-us 600 >/tmp/sust-bench.txt 2>&1 &
BPID=$!
t=0
while kill -0 "$BPID" 2>/dev/null; do
    sleep 20; t=$((t+20))
    echo "  t=${t}s  rss=$(rss) kB"
done
echo "resultado:"; grep -E "throughput|latencia e2e|fotogramas" /tmp/sust-bench.txt | sed 's/^/  /'
echo "RSS final: $(rss) kB"
