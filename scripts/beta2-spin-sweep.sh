#!/usr/bin/env bash
#
# Barrido del spin adaptativo del cliente, con UN solo daemon (solo cambia el
# cliente), tandas largas para percentiles estables. Reporta p50/p95/p99 e2e y
# el p99/max del daemon, para ver cuánto del tail p99 es la latencia de despertar
# del eventfd (que el spin elimina) y cuánto es del propio daemon/NPU.
set -u
cd "$(dirname "$0")/.."

FRAMES="${FRAMES:-15000}"
WARMUP="${WARMUP:-2000}"
REPS="${REPS:-2}"
SPINS="${SPINS:-0 300 600 1200}"
DAEMON_CPU=3
CLIENT_CPU=2

DAEMON=./build/apps/daemon/p5hrtd
CLIENT=./build/apps/client/p5hrt-bench-client
SOCK=/tmp/p5hrt-spin.sock

gov=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
orig="$(cat "$gov" 2>/dev/null || echo ondemand)"
setgov() { for c in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo "$1" | sudo tee "$c" >/dev/null 2>&1; done; }
cleanup() { [ -n "${DPID:-}" ] && kill "$DPID" 2>/dev/null; wait "${DPID:-}" 2>/dev/null; setgov "$orig"; }
trap cleanup EXIT

setgov performance; sleep 0.5
pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK"
taskset -c "$DAEMON_CPU" "$DAEMON" --socket "$SOCK" --models models/telemetry --affinity "$DAEMON_CPU" \
    >/tmp/beta2-spin-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
kill -0 "$DPID" 2>/dev/null || { echo "daemon no arranco"; cat /tmp/beta2-spin-daemon.log; exit 1; }

printf "%-8s %-5s %8s %8s %8s %8s | %8s %8s\n" spin_us rep e2e_p50 e2e_p95 e2e_p99 e2e_max dmn_p99 dmn_max
for spin in $SPINS; do
    for r in $(seq 1 "$REPS"); do
        out="$(taskset -c "$CLIENT_CPU" "$CLIENT" --socket "$SOCK" --model telemetry-v1 \
            --in-flight 1 --frames "$FRAMES" --warmup "$WARMUP" --spin-us "$spin" 2>&1)"
        read p50 p95 p99 mx < <(echo "$out" | awk '/latencia e2e/{print $5, $9, $11, $13}')
        read dp99 dmx < <(echo "$out" | awk '/latencia daemon/{print $8, $10}')
        printf "%-8s %-5s %8s %8s %8s %8s | %8s %8s\n" "$spin" "$r" "$p50" "$p95" "$p99" "$mx" "$dp99" "$dmx"
    done
done
