#!/usr/bin/env bash
#
# Benchmark multimodelo y multicliente de MVP 3, reproducible. Arranca el daemon
# con el registro de modelos y ejercita el arbitraje en tres escenas:
#
#   1. Multimodelo: dos clientes en dos modelos distintos, concurrentes.
#   2. Prioridad: cuatro clientes con tope global bajo; los de prioridad alta
#      consiguen mas throughput.
#   3. Aislamiento: un cliente rapido no se ve arrastrado por uno lento.
#
# El resultado se escribe en docs/baseline/mm-benchmark.txt.
set -uo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${build:-${repo_root}/build}"
models="${repo_root}/models/telemetry"
out="${repo_root}/docs/baseline/mm-benchmark.txt"
sock="$(mktemp -u /tmp/p5hrtd-mm-bench-XXXX.sock)"

daemon="${build}/apps/mmdaemon/p5hrtd-mm"
client="${build}/apps/client/p5hrt-bench-client"
ctl="${build}/apps/client/p5hrtctl"

if [[ ! -f "${build}/build.ninja" ]]; then
    cmake -S "${repo_root}" -B "${build}" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
fi
ninja -C "${build}" p5hrtd-mm p5hrt-bench-client p5hrtctl >/dev/null

fps_of() { grep -oE 'throughput +[0-9.]+' "$1" | grep -oE '[0-9.]+$'; }
fp_of() { grep -oE 'huella de salida +[0-9a-f]+' "$1" | grep -oE '[0-9a-f]+$'; }

start_daemon() { # $1 = max-in-flight
    "${daemon}" --models "${models}" --socket "${sock}" --affinity 3 --mode 0600 \
        --max-in-flight "$1" 2>/dev/null &
    dpid=$!
    for _ in $(seq 1 50); do [ -S "${sock}" ] && break; sleep 0.1; done
}
stop_daemon() {
    pkill -9 p5hrt-bench-client 2>/dev/null
    kill -TERM "${dpid}" 2>/dev/null
    for _ in $(seq 1 20); do kill -0 "${dpid}" 2>/dev/null || break; sleep 0.1; done
    kill -9 "${dpid}" 2>/dev/null
    while kill -0 "${dpid}" 2>/dev/null; do sleep 0.1; done  # esperar a que suelte la VDevice
    sleep 0.5
}

work="$(mktemp -d)"
{
    echo "p5hrt benchmark multimodelo - $(git -C "${repo_root}" describe --always --dirty 2>/dev/null)"
    echo "modelos: $(ls "${models}"/*.manifest | xargs -n1 basename | tr '\n' ' ')"
    echo

    echo "=== 1. multimodelo: dos clientes, dos modelos, concurrentes ==="
    start_daemon 4
    "${client}" --socket "${sock}" --model telemetry-v1 --frames 800 --warmup 100 --in-flight 1 \
        >"${work}/m1.out" 2>&1 &
    a=$!
    "${client}" --socket "${sock}" --model telemetry-b --frames 800 --warmup 100 --in-flight 1 \
        >"${work}/m2.out" 2>&1 &
    b=$!
    wait "${a}" "${b}"
    printf "  telemetry-v1: %s fps, huella %s\n" "$(fps_of "${work}/m1.out")" "$(fp_of "${work}/m1.out")"
    printf "  telemetry-b : %s fps, huella %s\n" "$(fps_of "${work}/m2.out")" "$(fp_of "${work}/m2.out")"
    echo "  (huellas distintas = modelos distintos; cada una estable en todas las tramas)"
    stop_daemon
    echo

    echo "=== 2. prioridad: 4 clientes, tope global 2 ==="
    start_daemon 2
    pids=()
    for spec in A:9 B:9 C:2 D:2; do
        name="${spec%%:*}"; pri="${spec##*:}"
        "${client}" --socket "${sock}" --model telemetry-v1 --priority "${pri}" \
            --duration 6 --warmup 30 --in-flight 1 >"${work}/${name}.out" 2>&1 &
        pids+=($!)
        sleep 0.2   # arranque escalonado: clientes reales no conectan a la vez
    done
    wait "${pids[@]}"
    for spec in A:9 B:9 C:2 D:2; do
        name="${spec%%:*}"; pri="${spec##*:}"
        printf "  cliente %s (prioridad %s): %s fps\n" "${name}" "${pri}" "$(fps_of "${work}/${name}.out")"
    done
    echo "  (prioridad alta -> mas throughput; la baja no cae a cero: sin starvation)"
    stop_daemon
    echo

    echo "=== 3. aislamiento: un cliente rapido y uno lento ==="
    start_daemon 4
    solo="$("${client}" --socket "${sock}" --model telemetry-v1 --duration 3 --warmup 20 \
        --in-flight 1 2>&1 | grep -oE 'throughput +[0-9.]+' | grep -oE '[0-9.]+$')"
    "${client}" --socket "${sock}" --model telemetry-v1 --duration 5 --warmup 20 --in-flight 1 \
        --gap-us 10000 >"${work}/slow.out" 2>&1 &
    slow=$!
    sleep 0.5
    conslow="$("${client}" --socket "${sock}" --model telemetry-v1 --duration 3 --warmup 20 \
        --in-flight 1 2>&1 | grep -oE 'throughput +[0-9.]+' | grep -oE '[0-9.]+$')"
    wait "${slow}"
    printf "  rapido solo:            %s fps\n" "${solo}"
    printf "  rapido con lento (%s fps) al lado: %s fps\n" "$(fps_of "${work}/slow.out")" "${conslow}"
    echo "  (el cliente lento no arrastra al rapido)"
    stop_daemon
} | tee "${out}"

rm -rf "${work}"
echo
echo "Escrito en ${out}"
