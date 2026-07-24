#!/usr/bin/env bash
#
# Prueba sostenida de una hora a traves del daemon (ultimo criterio de MVP 1).
#
# Arranca p5hrtd, corre p5hrt-bench-client una hora y muestrea el RSS del daemon
# en paralelo. La evidencia de estabilidad son tres cosas: throughput y
# latencias sobre mas de un millon de tramas, huella de salida estable en toda
# la hora (ninguna corrupcion), y RSS del daemon plano (ninguna fuga).
#
# El daemon de MVP 1 sirve a un cliente en linea, asi que no se pueden consultar
# metricas por p5hrtctl mientras el soak tiene la sesion. Por eso el RSS se lee
# de /proc, que no depende del socket.
set -uo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${repo_root}/build"
out_dir="${repo_root}/docs/baseline"
hef="${repo_root}/models/telemetry/telemetry.hef"
models="${repo_root}/models/telemetry"
sock="$(mktemp -u /tmp/p5hrtd-soak-XXXX.sock)"
duration="${1:-3600}"
in_flight="${2:-4}"

report="${out_dir}/soak-daemon-1h.txt"
rss_log="${out_dir}/soak-daemon-1h.rss.tsv"
client_out="$(mktemp)"

mkdir -p "${out_dir}"

if [[ ! -f "${build}/build.ninja" ]]; then
    cmake -S "${repo_root}" -B "${build}" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
fi
ninja -C "${build}" p5hrtd p5hrt-bench-client >/dev/null

daemon="${build}/apps/daemon/p5hrtd"
client="${build}/apps/client/p5hrt-bench-client"

"${daemon}" --models "${models}" --socket "${sock}" --affinity 3 --mode 0600 2>"${client_out}.daemon" &
dpid=$!
cleanup() {
    kill "${dpid}" 2>/dev/null
    wait 2>/dev/null
    rm -f "${sock}" "${client_out}" "${client_out}.daemon"
}
trap cleanup EXIT

for _ in $(seq 1 50); do [ -S "${sock}" ] && break; sleep 0.1; done
if ! kill -0 "${dpid}" 2>/dev/null; then
    echo "el daemon no arranco" >&2
    cat "${client_out}.daemon" >&2
    exit 1
fi

started_at="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
rss_of() { awk '/VmRSS/{print $2}' "/proc/${dpid}/status" 2>/dev/null; }

# Cliente en segundo plano; mientras corre, se muestrea el RSS del daemon.
"${client}" --socket "${sock}" --model telemetry-v1 --duration "${duration}" --warmup 300 --in-flight "${in_flight}" \
    >"${client_out}" 2>&1 &
cpid=$!

printf 'segundos\trss_kb\ttemp_c\n' >"${rss_log}"
elapsed=0
interval=60
# Sleep antes de muestrear: la primera muestra cae en t=interval, con el
# calentamiento (300 tramas) hecho y todas las paginas del daemon ya faulteadas.
# Asi el chequeo de fuga compara regimen contra regimen, no arranque contra fin.
while kill -0 "${cpid}" 2>/dev/null; do
    sleep "${interval}"
    elapsed=$((elapsed + interval))
    kill -0 "${cpid}" 2>/dev/null || break
    rss="$(rss_of)"
    temp="$(vcgencmd measure_temp 2>/dev/null | grep -oE '[0-9.]+' | head -1 || echo '')"
    printf '%s\t%s\t%s\n' "${elapsed}" "${rss:-NA}" "${temp:-NA}" >>"${rss_log}"
done
wait "${cpid}"
client_rc=$?
finished_at="$(date -u +%Y-%m-%dT%H:%M:%SZ)"

# Cerrar el daemon limpiamente para que su fin quede registrado.
kill -TERM "${dpid}" 2>/dev/null
for _ in $(seq 1 30); do kill -0 "${dpid}" 2>/dev/null || break; sleep 0.1; done

# Resumen del RSS: primero (tras calentar), minimo, maximo, ultimo.
rss_summary="$(awk -F'\t' 'NR>1 && $2!="NA"{
    if(first==""){first=$2}
    if(min==""||$2<min){min=$2}
    if(max==""||$2>max){max=$2}
    last=$2; n++
} END{printf "muestras=%d  primera=%s kB  min=%s kB  max=%s kB  ultima=%s kB  crecimiento=%d kB", n, first, min, max, last, last-first}' "${rss_log}")"
temp_max="$(awk -F'\t' 'NR>1 && $3!="NA" && $3>m{m=$3} END{print m}' "${rss_log}")"

{
    echo "p5hrt soak del daemon - $(git -C "${repo_root}" describe --always --dirty 2>/dev/null)"
    echo "inicio ${started_at}   fin ${finished_at}"
    echo "duracion solicitada ${duration} s, in-flight ${in_flight}"
    echo
    echo "=== informe del cliente ==="
    cat "${client_out}"
    echo
    echo "=== RSS del daemon (de /proc, sin tocar el socket) ==="
    echo "${rss_summary}"
    echo "temperatura maxima durante el soak: ${temp_max} C"
    echo
    echo "=== log del daemon ==="
    cat "${client_out}.daemon"
} >"${report}"

cat "${report}"
echo
echo "Informe en ${report}"
echo "Serie de RSS en ${rss_log}"
exit "${client_rc}"
