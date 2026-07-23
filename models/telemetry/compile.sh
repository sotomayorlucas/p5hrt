#!/usr/bin/env bash
#
# Construye el ONNX del clasificador de telemetría y lo compila a HEF con el
# Dataflow Compiler dentro del contenedor conway-dfc (x86 emulado con qemu).
#
# El DFC bajo qemu es lento: la compilación puede tardar bastante. Pensado para
# lanzarse en segundo plano.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
image="${P5HRT_DFC_IMAGE:-conway-dfc:fixed}"

echo "=== 1/2: construyendo ONNX (python nativo) ==="
python3 "${here}/build_onnx.py" --output "${here}/telemetry.onnx"

echo
echo "=== 2/2: compilando a HEF en ${image} (qemu, lento) ==="
docker run --rm \
    -v "${here}:/work" \
    -w /work \
    "${image}" \
    python3 compile_hef.py

echo
echo "Listo: ${here}/telemetry.hef"
ls -la "${here}/telemetry.hef"
