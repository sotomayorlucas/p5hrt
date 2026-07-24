#!/usr/bin/env bash
# Prueba de la captura de datos de entrenamiento: graba dos etiquetas al mismo
# dataset (sin daemon) y comprueba que dataset-info las cuenta.
set -u
cd "$(dirname "$0")/.."
HP=./build/apps/homepulse/homepulse
DS=/tmp/p5hrt-train.p5ds
rm -f "$DS"

echo "=== grabar etiqueta 'reposo' (~3 s estres) ==="
timeout 6 "$HP" --record "$DS" --label reposo --stress --duration 3 2>&1 | tail -2

echo
echo "=== grabar etiqueta 'compilacion' al mismo dataset ==="
timeout 6 "$HP" --record "$DS" --label compilacion --stress --duration 3 2>&1 | tail -2

echo
echo "=== error esperado: etiqueta inexistente ==="
"$HP" --record "$DS" --label noexiste --duration 1 2>&1 | head -1; echo "rc=${PIPESTATUS[0]}"

echo
echo "=== dataset-info ==="
"$HP" --dataset-info "$DS" 2>&1

rm -f "$DS"
