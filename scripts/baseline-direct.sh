#!/usr/bin/env bash
#
# Regenera la linea base de ejecucion directa contra HailoRT.
#
# Tres modelos oficiales que cubren los tres regimenes que interesan en MVP 0:
# contexto unico (donde el asincrono gana), multicontexto ligero y
# multicontexto pesado (donde no gana nada). Los resultados se versionan en
# docs/baseline/ y son la referencia contra la que se comparara el daemon.
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${P5HRT_BUILD_DIR:-${repo_root}/build}"
out_dir="${1:-${repo_root}/docs/baseline}"
models_dir="${P5HRT_MODELS_DIR:-/usr/share/hailo-models}"

if [[ ! -f "${build_dir}/build.ninja" ]]; then
    cmake -S "${repo_root}" -B "${build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
fi
ninja -C "${build_dir}"

direct="${build_dir}/bench/direct/p5hrt-direct"
mkdir -p "${out_dir}"

# nombre:hef:fotogramas:profundidades
#
# Los multicontexto solo se barren hasta 4: ya sabemos que su throughput es
# plano y alargar el barrido solo gasta tiempo de banco.
runs=(
    "yolov6n:yolov6n_h8l.hef:1200:1,2,3,4,5,6,8"
    "scrfd_2.5g:scrfd_2.5g_h8l.hef:600:1,2,4"
    "resnet_v1_50:resnet_v1_50_h8l.hef:300:1,2,4"
)

failed=0
for run in "${runs[@]}"; do
    IFS=':' read -r name hef frames depths <<<"${run}"
    hef_path="${models_dir}/${hef}"
    if [[ ! -f "${hef_path}" ]]; then
        echo "aviso: ${hef_path} no existe, se omite" >&2
        continue
    fi

    echo "== ${name} (${frames} fotogramas, profundidades ${depths})"
    # Una sola ejecucion emite los dos formatos: si se lanzara dos veces, el
    # .txt y el .json de la linea base describirian mediciones distintas.
    "${direct}" --hef "${hef_path}" --frames "${frames}" --warmup 150 \
        --in-flight "${depths}" --hw-latency --affinity 3 \
        --output "${out_dir}/direct-${name}.txt" \
        --json-output "${out_dir}/direct-${name}.json" || failed=1
    grep -E "^  (sync|async)" "${out_dir}/direct-${name}.txt" || true
done

echo
echo "Linea base escrita en ${out_dir}"
if [[ ${failed} -ne 0 ]]; then
    echo "alguna fase termino con error; revisa los informes" >&2
    exit 1
fi
