#!/usr/bin/env bash
#
# Regenera la linea base del banco: barrido de profundidad de cola por coste de
# preprocesamiento sobre el modelo de contexto unico.
#
# Es la medicion que localiza donde el host deja de poder alimentar al Hailo, y
# la referencia contra la que se comparara el preprocesamiento NEON de MVP 2.
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${P5HRT_BUILD_DIR:-${repo_root}/build}"
out_dir="${1:-${repo_root}/docs/baseline}"
models_dir="${P5HRT_MODELS_DIR:-/usr/share/hailo-models}"
hef="${models_dir}/yolov6n_h8l.hef"

if [[ ! -f "${hef}" ]]; then
    echo "no existe ${hef}" >&2
    exit 1
fi

if [[ ! -f "${build_dir}/build.ninja" ]]; then
    cmake -S "${repo_root}" -B "${build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
fi
ninja -C "${build_dir}"
mkdir -p "${out_dir}"

# Se mide con el governor tal cual este el sistema, no con performance: asi
# esta tomado el resto de la linea base y el efecto que se busca aqui es de
# decenas por ciento, muy por encima del ruido del governor.
"${build_dir}/bench/suite/p5hrt-bench" \
    --hef "${hef}" \
    --in-flight 1,3,5 \
    --preprocess 0,1,2,4,8 \
    --repeat 3 \
    --frames 400 \
    --warmup 100 \
    --affinity 3 \
    --output "${out_dir}/bench-preprocess-sweep.txt" \
    --json-output "${out_dir}/bench-preprocess-sweep.json"

grep -E "^  async" "${out_dir}/bench-preprocess-sweep.txt" || true
echo
echo "Linea base del banco escrita en ${out_dir}"
