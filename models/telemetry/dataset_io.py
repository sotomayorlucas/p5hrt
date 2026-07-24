"""Lectura y escritura del formato .p5ds, idéntico al de persist::Dataset (C++).

Cabecera de 64 bytes + registros de tamaño fijo (etiqueta uint32 + relleno + los
window_samples*feature_count floats de la ventana). Así los datos capturados en
la Pi con `homepulse --record` y los sintéticos se entrenan con el mismo código.
"""

import struct
import numpy as np

MAGIC = 0x50354453  # "P5DS" como en dataset.cpp
VERSION = 1
_HEADER = struct.Struct("<QIIIIQ32s")  # magic, version, W, F, classes, count, reserved
_RECHEAD = struct.Struct("<II")  # etiqueta + relleno


def write_dataset(path, X, y, classes):
    """Escribe un dataset nuevo. X: [N, W, F] float32; y: [N] int."""
    X = np.asarray(X, dtype=np.float32)
    y = np.asarray(y, dtype=np.uint32)
    n, w, f = X.shape
    assert y.shape[0] == n
    with open(path, "wb") as fh:
        fh.write(_HEADER.pack(MAGIC, VERSION, w, f, classes, n, b"\x00" * 32))
        for i in range(n):
            fh.write(_RECHEAD.pack(int(y[i]), 0))
            fh.write(X[i].astype(np.float32).tobytes())


def read_dataset(path):
    """Devuelve (X [N,W,F] float32, y [N] int32, classes)."""
    with open(path, "rb") as fh:
        head = fh.read(_HEADER.size)
        magic, version, w, f, classes, count, _ = _HEADER.unpack(head)
        if magic != MAGIC or version != VERSION:
            raise ValueError(f"{path} no es un dataset P5HRT")
        floats = w * f
        rec_size = _RECHEAD.size + floats * 4
        y = np.empty(count, dtype=np.int32)
        X = np.empty((count, w, f), dtype=np.float32)
        for i in range(count):
            rec = fh.read(rec_size)
            label, _pad = _RECHEAD.unpack_from(rec, 0)
            y[i] = label
            X[i] = np.frombuffer(rec, dtype=np.float32, count=floats,
                                 offset=_RECHEAD.size).reshape(w, f)
    return X, y, classes
