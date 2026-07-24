#!/usr/bin/env bash
# Captura latencias e2e bajo cargas etiquetadas, para el sensor por jitter: la
# Pi debe poder reconocer su estado de carga SOLO por como le tiembla el pulso
# (la distribucion de latencia), sin leer /proc. Pausa el soak, arranca un daemon
# manual y mide bajo reposo / 2 nucleos / 4 nucleos de carga de CPU.
set -u
cd "$(dirname "$0")/.."
DAEMON=./build/apps/daemon/p5hrtd
CLIENT=./build/apps/client/p5hrt-bench-client
SOCK=/tmp/p5hrt-jitter.sock
FRAMES="${FRAMES:-30000}"

echo "pausando el soak..."
sudo systemctl stop homepulse p5hrtd 2>/dev/null; sleep 1
pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK"
"$DAEMON" --socket "$SOCK" --models models/telemetry >/tmp/jitter-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
kill -0 "$DPID" 2>/dev/null || { echo "daemon no arranco"; cat /tmp/jitter-daemon.log; exit 1; }

run_load() {  # nombre  n_nucleos_de_carga
    local name="$1" ncores="$2"
    local pids=()
    for _ in $(seq 1 "$ncores"); do bash -c 'while :; do :; done' & pids+=("$!"); done
    sleep 1
    taskset -c 2 "$CLIENT" --socket "$SOCK" --model telemetry-v1 --in-flight 1 \
        --frames "$FRAMES" --warmup 500 --spin-us 600 \
        --dump-latencies "/tmp/lat_${name}.txt" >/dev/null 2>&1
    # Solo si hay burners: 'wait' sin argumentos esperaria a TODOS los hijos,
    # incluido el daemon manual (que corre para siempre) -> deadlock.
    if [ "${#pids[@]}" -gt 0 ]; then
        for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done
        wait "${pids[@]}" 2>/dev/null
    fi
    sleep 1
    echo "  ${name}: $(wc -l < /tmp/lat_${name}.txt) latencias"
}

echo "capturando bajo 3 cargas..."
run_load reposo 0
run_load cpu2 2
run_load cpu4 4

kill "$DPID" 2>/dev/null; wait "$DPID" 2>/dev/null
echo "reanudando el soak..."
sudo systemctl start p5hrtd; sleep 1; sudo systemctl start homepulse
echo "listo: /tmp/lat_reposo.txt /tmp/lat_cpu2.txt /tmp/lat_cpu4.txt"
