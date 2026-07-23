#!/usr/bin/env bash
#
# Mide una mitad del experimento PCIe. Existe para que las dos mitades usen
# exactamente la misma configuracion: si cada una se lanzara a mano con
# parametros distintos, la comparacion no valdria nada.
#
#   scripts/pcie-measure.sh gen3     # antes de cambiar nada
#   scripts/pcie-measure.sh gen2     # despues de reiniciar en Gen 2
set -euo pipefail

label="${1:-}"
[[ -n "${label}" ]] || {
    echo "uso: $0 {gen2|gen3}" >&2
    exit 2
}

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${P5HRT_BUILD_DIR:-${repo_root}/build}"
out_dir="${repo_root}/docs/baseline"
models_dir="${P5HRT_MODELS_DIR:-/usr/share/hailo-models}"
device="${P5HRT_HAILO_BDF:-0001:01:00.0}"

if [[ ! -f "${build_dir}/build.ninja" ]]; then
    cmake -S "${repo_root}" -B "${build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
fi
ninja -C "${build_dir}"
mkdir -p "${out_dir}"

speed="$(cat "/sys/bus/pci/devices/${device}/current_link_speed" 2>/dev/null || echo desconocida)"
echo "Enlace negociado ahora mismo: ${speed}"
case "${label}:${speed}" in
    gen2:"5.0 GT/s PCIe" | gen3:"8.0 GT/s PCIe") ;;
    *)
        echo "AVISO: la etiqueta '${label}' no concuerda con el enlace '${speed}'." >&2
        echo "       Comprueba que has reiniciado tras cambiar config.txt." >&2
        ;;
esac

# yolov6n es el unico HEF de contexto unico del sistema y por tanto el unico
# que llega a mover trafico suficiente para que el enlace importe: 1.39 MB por
# fotograma a mas de 300 fps.
"${build_dir}/bench/direct/p5hrt-direct" \
    --hef "${models_dir}/yolov6n_h8l.hef" \
    --frames 1200 --warmup 150 --async-only --in-flight 1,2,3,4,5,6,8 \
    --hw-latency --affinity 3 \
    --output "${out_dir}/pcie-${label}.txt" \
    --json-output "${out_dir}/pcie-${label}.json"

grep -E "^  async" "${out_dir}/pcie-${label}.txt" | head -8
echo
echo "Escrito en ${out_dir}/pcie-${label}.{txt,json}"

other="gen3"
[[ "${label}" == "gen3" ]] && other="gen2"
if [[ -f "${out_dir}/pcie-${other}.txt" ]]; then
    echo
    echo "Comparacion con ${other}:"
    printf "  %-6s %-8s %10s %10s %10s\n" vuelo mitad fps p50 p99
    for half in gen2 gen3; do
        [[ -f "${out_dir}/pcie-${half}.txt" ]] || continue
        awk -v h="${half}" '/^  async/ && NF >= 9 {printf "  %-6s %-8s %10s %10s %10s\n", $2, h, $4, $5, $8}' \
            "${out_dir}/pcie-${half}.txt"
    done
fi
