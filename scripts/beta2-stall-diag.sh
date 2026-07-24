#!/usr/bin/env bash
# Diagnostico del stall sostenido: corre un bench largo (con y sin spin) y, tras
# el timeout, comprueba si el daemon murio o solo se colgo (lost wakeup). Vuelca
# el log del daemon. Aisla si el spin es la causa.
set -u
cd "$(dirname "$0")/.."
DAEMON=./build/apps/daemon/p5hrtd
CLIENT=./build/apps/client/p5hrt-bench-client
SOCK=/tmp/p5hrt-stall.sock
FRAMES="${FRAMES:-80000}"
SPIN="${SPIN:-0}"

gov=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
orig="$(cat "$gov" 2>/dev/null || echo ondemand)"
setgov() { for c in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo "$1" | sudo tee "$c" >/dev/null 2>&1; done; }
cleanup() { [ -n "${DPID:-}" ] && kill "$DPID" 2>/dev/null; wait "${DPID:-}" 2>/dev/null; setgov "$orig"; }
trap cleanup EXIT

setgov performance; sleep 0.5
pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK"
taskset -c 3 "$DAEMON" --socket "$SOCK" --models models/telemetry --affinity 3 >/tmp/stall-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
kill -0 "$DPID" 2>/dev/null || { echo "daemon no arranco"; cat /tmp/stall-daemon.log; exit 1; }

echo "=== bench largo: --frames $FRAMES --spin-us $SPIN ==="
t0=$(date +%s)
out="$(taskset -c 2 "$CLIENT" --socket "$SOCK" --model telemetry-v1 --in-flight 1 \
    --frames "$FRAMES" --warmup 200 --spin-us "$SPIN" 2>&1)"
t1=$(date +%s)
echo "duro $((t1-t0))s"
echo "$out" | grep -E "throughput|latencia|tiempo de espera|fallidos" | sed 's/^/  /'

echo "=== tras el bench: daemon vivo? ==="
if kill -0 "$DPID" 2>/dev/null; then
    echo "  daemon VIVO (pid $DPID). Probando si responde a un bench corto..."
    probe="$(taskset -c 2 "$CLIENT" --socket "$SOCK" --model telemetry-v1 --in-flight 1 \
        --frames 2000 --warmup 50 --spin-us 0 2>&1)"
    echo "$probe" | grep -E "throughput|tiempo de espera" | sed 's/^/    /'
else
    echo "  daemon MUERTO (crash)"
fi
echo "=== log del daemon (cola) ==="
tail -8 /tmp/stall-daemon.log | sed 's/^/  /'
grep -iE "error|fallo|abort|assert|overflow" /tmp/stall-daemon.log | tail -5 | sed 's/^/  ERR: /'
