#!/usr/bin/env python3
"""
Construye el ONNX del clasificador de estados de telemetría de MVP 2.

Entrada: una ventana de 64 muestras x 16 features, como "imagen" 1 canal
(NCHW 1x1x64x16; en la representación NHWC de Hailo, 1x64x16x1, que coincide
byte a byte con el tensor [muestra][feature] que produce el Windower).

Salida: 8 logits, uno por estado (reposo, compilación, descarga, actualización,
transferencia, escaneo, carga intensiva, desconocido).

Arquitectura conv-only, que es la que el Dataflow Compiler traduce sin
sorpresas: tres convoluciones con stride que reducen la dimensión temporal, un
global average pool y una convolución 1x1 final que produce los logits.

Los pesos son aleatorios: la FORMA y el COSTE del modelo son reales, la
clasificación todavía no. Entrenar es un paso posterior que rellena estos pesos
sin cambiar la arquitectura ni, por tanto, el HEF.
"""

import argparse

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

WINDOW = 64      # muestras (dimensión temporal)
FEATURES = 16    # features por muestra
CLASSES = 8      # estados a clasificar

STATE_NAMES = [
    "reposo", "compilacion", "descarga", "actualizacion",
    "transferencia", "escaneo", "carga_intensiva", "desconocido",
]


def conv_weight(name, out_ch, in_ch, kh, kw, rng, scale=0.1):
    w = (rng.standard_normal((out_ch, in_ch, kh, kw)) * scale).astype(np.float32)
    return numpy_helper.from_array(w, name=name)


def bias(name, out_ch):
    return numpy_helper.from_array(np.zeros((out_ch,), dtype=np.float32), name=name)


def build(seed: int):
    rng = np.random.default_rng(seed)

    inits = []
    nodes = []

    # Conv1: 1 -> 8, k3, pad1, s1  ->  (8, 64, 16)
    inits += [conv_weight("w1", 8, 1, 3, 3, rng), bias("b1", 8)]
    nodes.append(helper.make_node(
        "Conv", ["input", "w1", "b1"], ["c1"], name="conv1",
        kernel_shape=[3, 3], pads=[1, 1, 1, 1], strides=[1, 1]))
    nodes.append(helper.make_node("Relu", ["c1"], ["r1"], name="relu1"))

    # Conv2: 8 -> 16, k3, pad1, s2  ->  (16, 32, 8)
    inits += [conv_weight("w2", 16, 8, 3, 3, rng), bias("b2", 16)]
    nodes.append(helper.make_node(
        "Conv", ["r1", "w2", "b2"], ["c2"], name="conv2",
        kernel_shape=[3, 3], pads=[1, 1, 1, 1], strides=[2, 2]))
    nodes.append(helper.make_node("Relu", ["c2"], ["r2"], name="relu2"))

    # Conv3: 16 -> 32, k3, pad1, s2  ->  (32, 16, 4)
    inits += [conv_weight("w3", 32, 16, 3, 3, rng), bias("b3", 32)]
    nodes.append(helper.make_node(
        "Conv", ["r2", "w3", "b3"], ["c3"], name="conv3",
        kernel_shape=[3, 3], pads=[1, 1, 1, 1], strides=[2, 2]))
    nodes.append(helper.make_node("Relu", ["c3"], ["r3"], name="relu3"))

    # Global average pool -> (32, 1, 1)
    nodes.append(helper.make_node("GlobalAveragePool", ["r3"], ["gap"], name="gap"))

    # Conv 1x1: 32 -> 8 logits  ->  (8, 1, 1)
    inits += [conv_weight("w4", CLASSES, 32, 1, 1, rng, scale=0.2), bias("b4", CLASSES)]
    nodes.append(helper.make_node(
        "Conv", ["gap", "w4", "b4"], ["output"], name="logits",
        kernel_shape=[1, 1], pads=[0, 0, 0, 0], strides=[1, 1]))

    input_info = helper.make_tensor_value_info(
        "input", TensorProto.FLOAT, [1, 1, WINDOW, FEATURES])
    output_info = helper.make_tensor_value_info(
        "output", TensorProto.FLOAT, [1, CLASSES, 1, 1])

    graph = helper.make_graph(nodes, "telemetry", [input_info], [output_info], inits)
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 9  # compatible con el onnxruntime del DFC
    onnx.checker.check_model(model)
    return model


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", default="telemetry.onnx")
    parser.add_argument("--seed", type=int, default=1)
    args = parser.parse_args()

    model = build(args.seed)
    onnx.save(model, args.output)
    params = sum(int(np.prod(t.dims)) for t in model.graph.initializer)
    print(f"ONNX escrito en {args.output}")
    print(f"entrada 1x1x{WINDOW}x{FEATURES}, salida {CLASSES} logits, {params} parametros")
    print(f"estados: {', '.join(STATE_NAMES)}")


if __name__ == "__main__":
    main()
