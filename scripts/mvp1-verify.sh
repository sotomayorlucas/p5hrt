#!/usr/bin/env bash
#
# Verificacion de los criterios de salida de MVP 1 que se pueden comprobar de
# una vez: resultado identico a la ejecucion directa, sobrecarga acotada,
# supervivencia a la muerte de un cliente y atencion a un segundo cliente.
set -uo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${repo_root}/build"
run_dir="$(mktemp -d)"
sock="${run_dir}/p5hrtd.sock"
hef="${repo_root}/models/telemetry/telemetry.hef"
models="${repo_root}/models/telemetry"
direct="${build}/bench/direct/p5hrt-direct"
daemon="${build}/apps/daemon/p5hrtd"
client="${build}/apps/client/p5hrt-bench-client"
ctl="${build}/apps/client/p5hrtctl"

fail=0
note() { printf '\n=== %s\n' "$*"; }
check() { if [ "$1" = "$2" ]; then echo "  OK   $3"; else echo "  FALLO $3 (esperado '$2', obtenido '$1')"; fail=1; fi; }

cleanup() { [ -n "${dpid:-}" ] && kill "${dpid}" 2>/dev/null; wait 2>/dev/null; rm -rf "${run_dir}"; }
trap cleanup EXIT

note "huella de referencia (p5hrt-direct)"
ref=$("${direct}" --hef "${hef}" --frames 100 --warmup 50 --sync-only 2>/dev/null | grep -oE 'huella de salida identica en todas las fases: [0-9a-f]+' | grep -oE '[0-9a-f]+$')
direct_fps=$("${direct}" --hef "${hef}" --frames 1000 --warmup 150 --async-only --in-flight 3 --affinity 3 2>/dev/null | awk '/^  async +3 / && $4 ~ /\./{print $4}')
echo "  referencia huella=${ref}  direct fps=${direct_fps}"

note "arrancar daemon"
"${daemon}" --models "${models}" --socket "${sock}" --affinity 3 --mode 0600 2>"${run_dir}/daemon.log" &
dpid=$!
for _ in $(seq 1 50); do [ -S "${sock}" ] && break; sleep 0.1; done
kill -0 "${dpid}" 2>/dev/null && echo "  daemon vivo (pid ${dpid})" || { echo "  FALLO: el daemon no arranco"; cat "${run_dir}/daemon.log"; exit 1; }

note "inferencia por el daemon y comparacion de huella"
out=$("${client}" --socket "${sock}" --model telemetry-v1 --frames 1000 --warmup 150 --in-flight 3 2>&1)
echo "${out}" | sed 's/^/  /'
got=$(echo "${out}" | grep -oE 'huella de salida   [0-9a-f]+' | grep -oE '[0-9a-f]+$')
daemon_fps=$(echo "${out}" | awk '/throughput/{print $2}')
check "${got}" "${ref}" "el daemon produce el mismo resultado que la ejecucion directa"

if [ -n "${direct_fps}" ] && [ -n "${daemon_fps}" ]; then
    loss=$(awk -v d="${direct_fps}" -v m="${daemon_fps}" 'BEGIN{printf "%.1f", 100*(d-m)/d}')
    within=$(awk -v d="${direct_fps}" -v m="${daemon_fps}" 'BEGIN{print (m >= 0.9*d) ? "si" : "no"}')
    echo "  sobrecarga de throughput: ${loss}% (direct ${direct_fps} -> daemon ${daemon_fps} fps)"
    check "${within}" "si" "perdida de throughput por debajo del 10%"
fi

note "muerte del cliente sin derribar el daemon"
# Cliente de larga duracion, matado a lo bruto a mitad.
"${client}" --socket "${sock}" --model telemetry-v1 --duration 10 --warmup 50 --in-flight 3 >/dev/null 2>&1 &
victim=$!
sleep 2
kill -9 "${victim}" 2>/dev/null
wait "${victim}" 2>/dev/null
sleep 1
kill -0 "${dpid}" 2>/dev/null && echo "  daemon sigue vivo tras el kill -9 del cliente" || { echo "  FALLO: el daemon murio con el cliente"; fail=1; }

note "segundo cliente despues de la muerte del primero"
out2=$("${client}" --socket "${sock}" --model telemetry-v1 --frames 300 --warmup 100 --in-flight 3 2>&1)
got2=$(echo "${out2}" | grep -oE 'huella de salida   [0-9a-f]+' | grep -oE '[0-9a-f]+$')
fps2=$(echo "${out2}" | awk '/throughput/{print $2}')
echo "  segundo cliente: huella=${got2} fps=${fps2}"
check "${got2}" "${ref}" "el segundo cliente obtiene el Hailo y el mismo resultado"

note "cierre limpio del daemon con SIGTERM"
kill -TERM "${dpid}" 2>/dev/null
for _ in $(seq 1 30); do kill -0 "${dpid}" 2>/dev/null || break; sleep 0.1; done
kill -0 "${dpid}" 2>/dev/null && { echo "  FALLO: el daemon no cerro con SIGTERM"; fail=1; } || echo "  OK   cerro limpio"
dpid=""

echo
if [ "${fail}" -eq 0 ]; then echo "MVP 1: todas las comprobaciones pasaron."; else echo "MVP 1: hubo fallos."; fi
exit "${fail}"
