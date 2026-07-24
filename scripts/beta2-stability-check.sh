#!/usr/bin/env bash
# Diagnostico de estabilidad: separa la carga de estado estable (una sesion
# persistente, como HomePulse) del churn de sesiones (abrir/cerrar repetido).
# A) Una sesion persistente bajo carga: muestrea RSS e hilos del daemon.
# B) Churn: N sesiones cortas seguidas; ve si los hilos/RSS crecen por sesion.
set -u
cd "$(dirname "$0")/.."

DAEMON=./build/apps/daemon/p5hrtd
CLIENT=./build/apps/client/p5hrt-bench-client
SOCK=/tmp/p5hrt-stab.sock
PERSIST_S="${PERSIST_S:-180}"
CHURN_N="${CHURN_N:-15}"

gov=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
orig="$(cat "$gov" 2>/dev/null || echo ondemand)"
setgov() { for c in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo "$1" | sudo tee "$c" >/dev/null 2>&1; done; }
cleanup() { [ -n "${DPID:-}" ] && kill "$DPID" 2>/dev/null; wait "${DPID:-}" 2>/dev/null; setgov "$orig"; }
trap cleanup EXIT

setgov performance; sleep 0.5
pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK"
taskset -c 3 "$DAEMON" --socket "$SOCK" --models models/telemetry --affinity 3 \
    >/tmp/beta2-stab-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
kill -0 "$DPID" 2>/dev/null || { echo "daemon no arranco"; cat /tmp/beta2-stab-daemon.log; exit 1; }

rss() { awk '/VmRSS/{print $2}' "/proc/$DPID/status" 2>/dev/null; }
thr() { awk '/Threads/{print $2}' "/proc/$DPID/status" 2>/dev/null; }

echo "=== A) UNA sesion persistente (${PERSIST_S}s) — patron de HomePulse ==="
echo "   t(s)  rss_kb  threads"
printf "   %4d  %6s  %s\n" 0 "$(rss)" "$(thr)"
taskset -c 2 "$CLIENT" --socket "$SOCK" --model telemetry-v1 --in-flight 1 \
    --duration "$PERSIST_S" --warmup 200 --spin-us 600 >/tmp/beta2-stab-persist.txt 2>&1 &
BPID=$!
t=0
while kill -0 "$BPID" 2>/dev/null; do
    sleep 20; t=$((t+20))
    printf "   %4d  %6s  %s\n" "$t" "$(rss)" "$(thr)"
done
echo "   resultado de la sesion persistente:"
grep -E "throughput|latencia e2e" /tmp/beta2-stab-persist.txt | sed 's/^/     /'

echo
echo "=== B) CHURN: ${CHURN_N} sesiones cortas seguidas ==="
echo "   sesion  rss_kb  threads"
printf "   %6d  %6s  %s\n" 0 "$(rss)" "$(thr)"
for i in $(seq 1 "$CHURN_N"); do
    taskset -c 2 "$CLIENT" --socket "$SOCK" --model telemetry-v1 --in-flight 1 \
        --frames 2000 --warmup 100 --spin-us 600 >/dev/null 2>&1
    printf "   %6d  %6s  %s\n" "$i" "$(rss)" "$(thr)"
done
