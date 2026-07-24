#!/usr/bin/env bash
#
# Soak de estabilidad de Beta 2: con el spin en produccion, muestrea la latencia
# p99, el throughput, el RSS del daemon y la temperatura a lo largo del tiempo.
# El criterio de salida pide que el runtime mantenga su rendimiento; esto lo
# comprueba (p99 sin deriva, RSS plano) de forma reproducible.
set -u
cd "$(dirname "$0")/.."

DURATION_MIN="${DURATION_MIN:-30}"
DAEMON=./build/apps/daemon/p5hrtd
CLIENT=./build/apps/client/p5hrt-bench-client
SOCK=/tmp/p5hrt-soak.sock
OUT="${OUT:-docs/baseline/beta2-soak.txt}"

gov=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
orig="$(cat "$gov" 2>/dev/null || echo ondemand)"
setgov() { for c in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo "$1" | sudo tee "$c" >/dev/null 2>&1; done; }
cleanup() { [ -n "${DPID:-}" ] && kill "$DPID" 2>/dev/null; wait "${DPID:-}" 2>/dev/null; setgov "$orig"; }
trap cleanup EXIT

setgov performance; sleep 0.5
pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK"
taskset -c 3 "$DAEMON" --socket "$SOCK" --models models/telemetry --affinity 3 \
    >/tmp/beta2-soak-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
kill -0 "$DPID" 2>/dev/null || { echo "daemon no arranco" | tee "$OUT"; exit 1; }

rss_kb() { awk '/VmRSS/{print $2}' "/proc/$1/status" 2>/dev/null; }
temp_c() { awk '{printf "%.1f", $1/1000}' /sys/class/thermal/thermal_zone0/temp 2>/dev/null; }

{
    echo "# beta2 soak - $(git describe --always --dirty 2>/dev/null) - $(date -u +%FT%TZ)"
    echo "# min  e2e_p99_us  fps      daemon_rss_kb  temp_c"
} > "$OUT"

end=$(( $(cut -d. -f1 /proc/uptime) + DURATION_MIN*60 ))
minute=0
while [ "$(cut -d. -f1 /proc/uptime)" -lt "$end" ]; do
    out="$(taskset -c 2 "$CLIENT" --socket "$SOCK" --model telemetry-v1 \
        --in-flight 1 --duration 25 --warmup 200 --spin-us 600 2>&1)"
    p99="$(echo "$out" | awk '/latencia e2e/{print $11}')"
    fps="$(echo "$out" | awk '/throughput/{print $2}')"
    printf "%4d  %10s  %-7s  %-13s  %s\n" "$minute" "$p99" "$fps" "$(rss_kb "$DPID")" "$(temp_c)" >> "$OUT"
    minute=$((minute+1))
done
echo "# fin" >> "$OUT"
