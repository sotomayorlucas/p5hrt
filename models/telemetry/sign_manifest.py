#!/usr/bin/env python3
"""Firma un manifiesto: escribe en su campo `checksum` el FNV-1a de 64 bits del
HEF, para que el daemon verifique la integridad al cargar el modelo.

El FNV-1a debe ser BIT A BIT el de core/tensor_hash.cpp: mismo offset basis
(1469598103934665603, no el canónico), mismo primo, y multiplicación módulo
2^64. Si no coincide, models::verify_hef rechaza el HEF al arrancar.
"""

import argparse
import os
import re

FNV_OFFSET = 1469598103934665603  # kFnvOffsetBasis (core/tensor_hash.hpp)
FNV_PRIME = 1099511628211         # kFnvPrime
MASK = (1 << 64) - 1


def fnv1a_file(path):
    h = FNV_OFFSET
    with open(path, "rb") as fh:
        while True:
            chunk = fh.read(65536)
            if not chunk:
                break
            for b in chunk:
                h ^= b
                h = (h * FNV_PRIME) & MASK
    return h


def read_manifest_value(text, key):
    m = re.search(rf"^\s*{re.escape(key)}\s*=\s*(.+?)\s*$", text, re.MULTILINE)
    return m.group(1) if m else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("manifest")
    ap.add_argument("--hef", default=None, help="por defecto, el 'hef =' del manifiesto")
    args = ap.parse_args()

    with open(args.manifest, "r", encoding="utf-8") as fh:
        text = fh.read()

    hef = args.hef or read_manifest_value(text, "hef")
    if hef is None:
        raise SystemExit("el manifiesto no declara 'hef ='")
    hef_path = hef if os.path.isabs(hef) else os.path.join(os.path.dirname(args.manifest), hef)
    if not os.path.exists(hef_path):
        raise SystemExit(f"no existe el HEF: {hef_path}")

    checksum = fnv1a_file(hef_path)

    if re.search(r"^\s*checksum\s*=", text, re.MULTILINE):
        text = re.sub(r"^(\s*checksum\s*=\s*).+$", rf"\g<1>{checksum}", text, flags=re.MULTILINE)
    else:
        text = text.rstrip("\n") + f"\nchecksum = {checksum}\n"

    with open(args.manifest, "w", encoding="utf-8") as fh:
        fh.write(text)
    print(f"firmado {args.manifest}: checksum = {checksum} (HEF {hef_path})")


if __name__ == "__main__":
    main()
