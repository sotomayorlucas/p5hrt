#!/usr/bin/env bash
#
# Prueba sostenida de varias horas del flujo de streaming (último criterio de
# MVP 2): telemetría real de /proc a 10 Hz, a través del daemon, durante horas.
#
# A 10 Hz el Hailo está casi libre; lo que se prueba es la estabilidad a largo
# plazo del motor: RSS plano (daemon y proceso), latencias estables, cero
# lecturas rotas acumuladas. La evidencia sale del resumen final de homepulse
# más el RSS leído de /proc.
set -uo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${repo_root}/build"
out_dir="${repo_root}/docs/baseline"
hef="${repo_root}/models/telemetry/telemetry.hef"
models="${repo_root}/models/telemetry"
sock="$(mktemp -u /tmp/p5hrtd-hp-XXXX.sock)"
duration="${1:-10800}" # 3 horas por defecto

report="${out_dir}/soak-homepulse.txt"
rss_log="${out_dir}/soak-homepulse.rss.tsv"
hp_out="$(mktemp)"
daemon_log="$(mktemp)"

mkdir -p "${out_dir}"

if [[ ! -f "${hef}" ]]; then
    echo "falta ${hef}; compílalo con models/telemetry/compile.sh" >&2
    exit 1
fi
if [[ ! -f "${build}/build.ninja" ]]; then
    cmake -S "${repo_root}" -B "${build}" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
fi
ninja -C "${build}" p5hrtd homepulse >/dev/null

daemon="${build}/apps/daemon/p5hrtd"
homepulse="${build}/apps/homepulse/homepulse"

"${daemon}" --models "${models}" --socket "${sock}" --affinity 3 --mode 0600 2>"${daemon_log}" &
dpid=$!
cleanup() {
    kill "${hpid:-}" "${dpid}" 2>/dev/null
    wait 2>/dev/null
    rm -f "${sock}" "${hp_out}" "${daemon_log}"
}
trap cleanup EXIT

for _ in $(seq 1 50); do [ -S "${sock}" ] && break; sleep 0.1; done
if ! kill -0 "${dpid}" 2>/dev/null; then
    echo "el daemon no arranco" >&2; cat "${daemon_log}" >&2; exit 1
fi

started_at="$(date -u +%Y-%m-%dT%H:%M:%SZ)"

event_log="$(mktemp -u /tmp/p5hrt-hp-soak-XXXX.eventlog)"
"${homepulse}" --socket "${sock}" --model telemetry-v1 --interval-ms 100 --profile latency \
    --capture-cpu 1 --process-cpu 2 --duration "${duration}" \
    --log-path "${event_log}" >"${hp_out}" 2>&1 &
hpid=$!

rss_of() { awk '/VmRSS/{print $2}' "/proc/$1/status" 2>/dev/null; }
printf 'segundos\tdaemon_kb\thomepulse_kb\ttemp_c\n' >"${rss_log}"
elapsed=0
interval=60
while kill -0 "${hpid}" 2>/dev/null; do
    sleep "${interval}"
    elapsed=$((elapsed + interval))
    kill -0 "${hpid}" 2>/dev/null || break
    temp="$(vcgencmd measure_temp 2>/dev/null | grep -oE '[0-9.]+' | head -1 || echo NA)"
    printf '%s\t%s\t%s\t%s\n' "${elapsed}" "$(rss_of "${dpid}")" "$(rss_of "${hpid}")" "${temp}" \
        >>"${rss_log}"
done
wait "${hpid}"
hp_rc=$?
finished_at="$(date -u +%Y-%m-%dT%H:%M:%SZ)"

kill -TERM "${dpid}" 2>/dev/null
for _ in $(seq 1 30); do kill -0 "${dpid}" 2>/dev/null || break; sleep 0.1; done

# Resumen del RSS: primera muestra (régimen), min, max, última, crecimiento.
summary() {
    awk -F'\t' -v col="$1" 'NR>1 && $col!="NA" && $col!="" {
        if(first==""){first=$col}
        if(min==""||$col<min){min=$col}
        if(max==""||$col>max){max=$col}
        last=$col; n++
    } END{printf "muestras=%d primera=%s min=%s max=%s ultima=%s crecimiento=%d kB", n, first, min, max, last, last-first}' \
        "${rss_log}"
}
temp_max="$(awk -F'\t' 'NR>1 && $4!="NA" && $4>m{m=$4} END{print m}' "${rss_log}")"

{
    echo "p5hrt soak de HomePulse - $(git -C "${repo_root}" describe --always --dirty 2>/dev/null)"
    echo "inicio ${started_at}   fin ${finished_at}"
    echo "telemetria real 10 Hz, perfil latency, ${duration} s"
    echo
    echo "=== resumen de homepulse ==="
    # Solo el bloque de resumen final, no las 10000+ lineas de estado.
    awk '/=== resumen ===/{p=1} p' "${hp_out}"
    echo
    echo "=== RSS del daemon (kB) ==="
    summary 2; echo
    echo "=== RSS de homepulse (kB) ==="
    summary 3; echo
    echo "temperatura maxima: ${temp_max} C"
    echo
    echo "=== registro de eventos (tamano fijo, acotado) ==="
    if [ -f "${event_log}" ]; then
        echo "fichero: ${event_log}  bytes: $(stat -c %s "${event_log}")"
        "${homepulse}" --dump-log "${event_log}" 2>&1 | head -1
        echo "ultimos eventos:"
        "${homepulse}" --dump-log "${event_log}" 2>&1 | tail -5
    fi
    echo
    echo "=== log del daemon ==="
    cat "${daemon_log}"
} >"${report}"
rm -f "${event_log}"

cat "${report}"
echo
echo "Informe en ${report}"
echo "Serie de RSS en ${rss_log}"
exit "${hp_rc}"
