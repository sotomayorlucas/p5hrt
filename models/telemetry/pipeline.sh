#!/usr/bin/env bash
#
# Pipeline completo del modelo de telemetría: dataset -> entrenar -> compilar a
# HEF -> firmar el manifiesto. Bootstrap con datos sintéticos (opción b); para
# datos reales, se sustituye gen_synthetic.py por sesiones de `homepulse --record`
# concatenadas en el mismo .p5ds y se salta el primer paso.
#
# Requiere el venv (.venv con torch/onnx) y la imagen conway-dfc para el DFC.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${here}"
PY="${here}/.venv/bin/python"
DATASET="${DATASET:-synthetic.p5ds}"
IMAGE="${P5HRT_DFC_IMAGE:-conway-dfc:fixed}"

if [ "${1:-}" != "--skip-gen" ]; then
    echo "=== 1/4: dataset sintético ==="
    "${PY}" gen_synthetic.py --out "${DATASET}" --per-class "${PER_CLASS:-2000}"
fi

echo "=== 2/4: entrenar y exportar ONNX ==="
"${PY}" train.py --dataset "${DATASET}" --epochs "${EPOCHS:-30}"

echo "=== 3/4: compilar a HEF con el DFC (docker, qemu, lento) ==="
docker run --rm -e CALIB=calib.npy -v "${here}:/work" -w /work "${IMAGE}" \
    python3 compile_hef.py telemetry telemetry.onnx telemetry.hef

echo "=== 4/4: firmar el manifiesto (checksum del HEF) ==="
"${PY}" sign_manifest.py telemetry.manifest

echo
echo "Listo. Modelo entrenado en telemetry.hef, manifiesto firmado."
echo "Despliega reiniciando p5hrtd con --models apuntando a este directorio."
