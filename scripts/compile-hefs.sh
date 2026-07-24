#!/usr/bin/env bash
# Compila los dos HEF nuevos en el contenedor DFC (qemu x86, lento): el
# clasificador dual (tiempo+espectro, 64x16) y la conv-DFT de ventana larga
# (512x16, deteccion de cron/GC). Cada uno con su calibracion y forma de entrada.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/../models/telemetry" && pwd)"
image="${P5HRT_DFC_IMAGE:-conway-dfc:fixed}"

compile() {  # NET ONNX HEF WINDOW FEATURES CALIB
    local net="$1" onnx="$2" hef="$3" win="$4" feat="$5" calib="$6"
    echo "=== compilando ${hef} (${win}x${feat}, calib ${calib}) ==="
    docker run --rm -v "${here}:/work" -w /work \
        -e WINDOW="${win}" -e FEATURES="${feat}" -e CALIB="${calib}" \
        "${image}" python3 compile_hef.py "${net}" "${onnx}" "${hef}"
    ls -la "${here}/${hef}"
}

compile telemetry_dual telemetry_dual.onnx telemetry_dual.hef 64 16 calib_dual.npy
echo
compile fft_long fft_long.onnx fft_long.hef 512 16 calib_long.npy
echo "listo: telemetry_dual.hef + fft_long.hef"
