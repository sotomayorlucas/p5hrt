#!/usr/bin/env bash
#
# Instrumento de medición de Beta 2: latencia y jitter del camino real (cliente
# -> daemon -> Hailo -> cliente), a in-flight 1 (round-trip puro, que es donde el
# tail p99 importa para un sistema de tiempo real).
#
# Fija el governor a performance mientras mide -para quitar el jitter de escalado
# de frecuencia y que el efecto de cada optimización sea visible- y lo restaura al
# salir. Pincha daemon y cliente en núcleos distintos. Varias repeticiones para
# ver la estabilidad entre tandas.
#
# Uso: beta2-bench.sh [etiqueta]   (la etiqueta encabeza la salida)
set -u
cd "$(dirname "$0")/.."

LABEL="${1:-baseline}"
FRAMES="${FRAMES:-5000}"
WARMUP="${WARMUP:-1000}"
INFLIGHT="${INFLIGHT:-1}"
REPS="${REPS:-3}"
DAEMON_CPU="${DAEMON_CPU:-3}"
CLIENT_CPU="${CLIENT_CPU:-2}"

DAEMON=./${BUILD:-build}/apps/daemon/p5hrtd
CLIENT=./${BUILD:-build}/apps/client/p5hrt-bench-client
SOCK=/tmp/p5hrt-beta2.sock

gov_path=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
orig_gov="$(cat "$gov_path" 2>/dev/null || echo ondemand)"
set_gov() { for c in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo "$1" | sudo tee "$c" >/dev/null 2>&1; done; }

cleanup() {
    [ -n "${DPID:-}" ] && kill "$DPID" 2>/dev/null
    wait "${DPID:-}" 2>/dev/null
    set_gov "$orig_gov"
}
trap cleanup EXIT

set_gov performance
sleep 0.5

pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK"
taskset -c "$DAEMON_CPU" "$DAEMON" --socket "$SOCK" --models models/telemetry \
    --affinity "$DAEMON_CPU" --max-in-flight 8 >/tmp/beta2-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
if ! kill -0 "$DPID" 2>/dev/null; then echo "daemon no arranco"; cat /tmp/beta2-daemon.log; exit 1; fi

echo "== beta2-bench [$LABEL]  frames=$FRAMES warmup=$WARMUP in-flight=$INFLIGHT reps=$REPS"
echo "   governor=performance  daemon_cpu=$DAEMON_CPU client_cpu=$CLIENT_CPU  isolated=[$(cat /sys/devices/system/cpu/isolated 2>/dev/null)]"
for r in $(seq 1 "$REPS"); do
    out="$(taskset -c "$CLIENT_CPU" "$CLIENT" --socket "$SOCK" --model telemetry-v1 \
        --in-flight "$INFLIGHT" --frames "$FRAMES" --warmup "$WARMUP" --spin-us "${SPIN_US:-0}" 2>&1)"
    e2e="$(echo "$out" | awk '/latencia e2e/{print}')"
    dev="$(echo "$out" | awk '/latencia daemon/{print}')"
    fps="$(echo "$out" | awk '/throughput/{print $2}')"
    printf "  rep %d  fps=%s\n     %s\n     %s\n" "$r" "$fps" "$e2e" "$dev"
done
