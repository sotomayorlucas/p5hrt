#!/usr/bin/env bash
#
# Regenera el informe completo de plataforma con un solo comando.
#
# Criterio de salida de la Etapa 0: la plataforma queda congelada cuando este
# informe puede reproducirse en cualquier momento y su resultado se guarda en
# el repositorio. docs/platform/ es esa foto congelada; reports/ es material
# de trabajo y no se versiona.
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${P5HRT_BUILD_DIR:-${repo_root}/build}"
out_dir="${1:-${repo_root}/docs/platform}"

if [[ ! -f "${build_dir}/build.ninja" ]]; then
    cmake -S "${repo_root}" -B "${build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
fi
ninja -C "${build_dir}"

probe="${build_dir}/tools/probe/p5hrt-probe"
mkdir -p "${out_dir}"

# El codigo de salida no interrumpe el guion: un informe que documenta un fallo
# vale mas que ningun informe. La severidad se refleja al final.
set +e
"${probe}" --output "${out_dir}/frozen.txt"
text_status=$?
"${probe}" --json --output "${out_dir}/frozen.json"
json_status=$?
set -e

cat "${out_dir}/frozen.txt"

echo
echo "Informe escrito en:"
echo "  ${out_dir}/frozen.txt"
echo "  ${out_dir}/frozen.json"

if [[ ${text_status} -ne 0 || ${json_status} -ne 0 ]]; then
    echo
    echo "p5hrt-probe informo errores: la plataforma NO cumple el criterio de salida." >&2
    exit 1
fi
