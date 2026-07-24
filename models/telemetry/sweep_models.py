#!/usr/bin/env python3
"""Genera clasificadores de capacidad creciente para medir latencia-vs-MACs.

Tesis del squeeze: el round-trip del daemon (~440 us) es casi todo coste fijo
(DMA, doorbell, activacion de contexto) sobre unos pocos convs; el computo real
son nanosegundos sobre 13 TOPS. Asi que el modelo puede crecer 1-2 ordenes de
magnitud en MACs a ~la misma latencia. Esto compila una escalera de modelos
(ancho x1, x2, x4, x8, x16) -pesos aleatorios: la latencia no depende de los
pesos, solo de la forma- y reporta sus MACs para graficar la meseta.
"""

import argparse
import numpy as np
import torch
import torch.nn as nn

import config

W, F, C = config.WINDOW_SAMPLES, config.FEATURE_COUNT, config.CLASSES


class Net(nn.Module):
    """Misma arquitectura conv-only del clasificador, ancho x m."""

    def __init__(self, m):
        super().__init__()
        c1, c2, c3 = 8 * m, 16 * m, 32 * m
        self.conv1 = nn.Conv2d(1, c1, 3, padding=1)
        self.conv2 = nn.Conv2d(c1, c2, 3, stride=2, padding=1)
        self.conv3 = nn.Conv2d(c2, c3, 3, stride=2, padding=1)
        self.head = nn.Conv2d(c3, C, 1)
        self.relu = nn.ReLU()

    def forward(self, x):
        x = self.relu(self.conv1(x))
        x = self.relu(self.conv2(x))
        x = self.relu(self.conv3(x))
        x = torch.mean(x, dim=(2, 3), keepdim=True)
        return self.head(x)


def macs(m):
    c1, c2, c3 = 8 * m, 16 * m, 32 * m
    return (c1 * 64 * 16 * 1 * 9      # conv1: out HxW 64x16, kernel 1x3x3
            + c2 * 32 * 8 * c1 * 9    # conv2: out 32x8, kernel c1x3x3
            + c3 * 16 * 4 * c2 * 9    # conv3: out 16x4, kernel c2x3x3
            + C * c3)                 # head 1x1 tras GAP


def export(m, path):
    torch.manual_seed(m)
    model = Net(m).eval()
    dummy = torch.zeros(1, 1, W, F)
    torch.onnx.export(model, dummy, path, input_names=["input"], output_names=["output"],
                      opset_version=13, dynamo=False)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--scales", default="1,2,4,8,16")
    args = ap.parse_args()
    scales = [int(s) for s in args.scales.split(",")]
    base = macs(1)
    print(f"{'m':>3} {'canales':>14} {'MACs':>12} {'x base':>8}  onnx")
    for m in scales:
        path = f"sweep_m{m}.onnx"
        export(m, path)
        mm = macs(m)
        print(f"{m:>3} {f'{8*m}/{16*m}/{32*m}':>14} {mm:>12,} {mm/base:>7.1f}x  {path}")


if __name__ == "__main__":
    main()
