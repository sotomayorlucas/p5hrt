#!/usr/bin/env bash
# Despliegue y validación del modelo entrenado: firma el manifiesto, arranca el
# daemon (que verifica el checksum del HEF al cargar) y comprueba que la
# clasificación RESPONDE al sistema -en reposo dice 'reposo', bajo carga de CPU
# cambia a un estado de cómputo-, no el placeholder uniforme de antes.
set -u
cd "$(dirname "$0")/.."

MODELS=models/telemetry
PY="${MODELS}/.venv/bin/python"
DAEMON=./build/apps/daemon/p5hrtd
HP=./build/apps/homepulse/homepulse
SOCK=/tmp/p5hrt-model.sock

echo "=== firmar el manifiesto (checksum del HEF entrenado) ==="
"${PY}" "${MODELS}/sign_manifest.py" "${MODELS}/telemetry.manifest"

pkill -f "$DAEMON" 2>/dev/null
sleep 1
rm -f "$SOCK"
stdbuf -oL "$DAEMON" --socket "$SOCK" --models "$MODELS" >/tmp/model-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
if ! kill -0 "$DPID" 2>/dev/null; then
    echo "el daemon no arrancó (¿checksum incorrecto?):"; cat /tmp/model-daemon.log; exit 1
fi
echo "daemon vivo; cargó el modelo firmado sin error de checksum."
grep -i "checksum\|verify\|error" /tmp/model-daemon.log | head -3 || true

echo
echo "=== fase A: sistema en reposo (~10 s) ==="
rm -f /tmp/model-idle.eventlog
timeout 12 "$HP" --socket "$SOCK" --model telemetry-v1 --duration 10 \
    --log-path /tmp/model-idle.eventlog >/dev/null 2>&1
echo "estados observados en reposo:"
"$HP" --dump-log /tmp/model-idle.eventlog 2>&1 | tail -4

echo
echo "=== fase B: bajo carga de CPU (~10 s) ==="
rm -f /tmp/model-load.eventlog
# Quemadores de CPU en los núcleos que no lleva el daemon/homepulse. Se
# autodestruyen por timeout; no hay que esperarlos.
for _ in 1 2 3; do timeout 12 bash -c 'while :; do :; done' & done
timeout 12 "$HP" --socket "$SOCK" --model telemetry-v1 --duration 10 \
    --log-path /tmp/model-load.eventlog >/dev/null 2>&1
echo "estados observados bajo carga:"
"$HP" --dump-log /tmp/model-load.eventlog 2>&1 | tail -4

kill "$DPID" 2>/dev/null
wait "$DPID" 2>/dev/null
