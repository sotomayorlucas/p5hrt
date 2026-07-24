#!/usr/bin/env python3
"""
Compila telemetry.onnx a telemetry.hef con el Dataflow Compiler.

Se ejecuta DENTRO del contenedor conway-dfc, donde vive hailo_sdk_client (x86,
emulado con qemu en la Pi). Flujo: traducir el ONNX, cuantizar con datos de
calibración representativos y compilar.

Los datos de calibración son ventanas normalizadas a [0,1], porque la
aplicación normaliza cada feature a ese rango antes de cuantizar. Eso fija la
escala de cuantización de la entrada del HEF.
"""

import os
import sys

import numpy as np

import sys as _sys
# Forma de entrada configurable por entorno: 64x16 para el clasificador, pero la
# conv-DFT de ventana larga (deteccion de cron/GC) usa 512x16. Por defecto, lo de
# siempre, para no tocar a los que ya llaman a este script.
WINDOW = int(os.environ.get("WINDOW", "64"))
FEATURES = int(os.environ.get("FEATURES", "16"))
NET = _sys.argv[1] if len(_sys.argv) > 1 else "telemetry"
ONNX = _sys.argv[2] if len(_sys.argv) > 2 else "telemetry.onnx"
HEF = _sys.argv[3] if len(_sys.argv) > 3 else "telemetry.hef"


def main():
    from hailo_sdk_client import ClientRunner

    runner = ClientRunner(hw_arch="hailo8l")

    print("traduciendo ONNX...", flush=True)
    try:
        runner.translate_onnx_model(
            ONNX,
            net_name=NET,
            start_node_names=["input"],
            end_node_names=["output"],
            net_input_shapes={"input": [1, 1, WINDOW, FEATURES]},
        )
    except Exception as exc:  # noqa: BLE001
        print(f"fallo la traduccion: {exc}", file=sys.stderr, flush=True)
        raise

    # Calibración: ventanas normalizadas [0,1] en NHWC (N, 64, 16, 1). Se usan
    # las del entrenamiento (calib.npy) para que la escala de cuantización salga
    # de datos reales del modelo, no de ruido. Si no está, se cae a ruido.
    import os
    calib_path = os.environ.get("CALIB", "calib.npy")
    if os.path.exists(calib_path):
        calib = np.load(calib_path).astype(np.float32)
        print(f"calibracion desde {calib_path}: {calib.shape}", flush=True)
    else:
        np.random.seed(0)
        calib = np.random.rand(256, WINDOW, FEATURES, 1).astype(np.float32)
        print("calibracion aleatoria (sin calib.npy)", flush=True)

    # El nombre de la capa de entrada en la representación de Hailo es
    # <net>/input_layer1. Si cambiara, optimize fallaría con un mensaje claro.
    calib_key = f"{NET}/input_layer1"
    print(f"cuantizando con {calib.shape[0]} muestras de calibracion...", flush=True)
    runner.optimize({calib_key: calib})

    print("compilando a HEF...", flush=True)
    hef = runner.compile()
    with open(HEF, "wb") as f:
        f.write(hef)
    print(f"HEF escrito: {HEF} ({len(hef)} bytes)", flush=True)


if __name__ == "__main__":
    main()
