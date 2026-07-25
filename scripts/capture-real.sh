#!/usr/bin/env bash
# Captura telemetria REAL bajo estados inducidos en el dispositivo, para reentrenar
# los modelos con datos reales (no sinteticos). Cada estado induce su carga y graba
# ~DUR s de ventanas etiquetadas al mismo .p5ds. Inducers robustos (sin gcc): forks,
# CPU y disco. Todo timeout-bounded; trap limpia.
set -u
trap 'kill $(jobs -p) 2>/dev/null; rm -f /tmp/cr_*' INT TERM EXIT
cd "$(dirname "$0")/.."
DS="${1:-/var/lib/p5hrt/real.p5ds}"
DUR="${2:-90}"
sudo rm -f "$DS"
K=()
cap() { echo ">>> '$1' ${DUR}s"; sudo /usr/bin/homepulse --record "$DS" --label "$1" --duration "$DUR" 2>/dev/null | tail -1; }
stopk() { for p in "${K[@]:-}"; do [ -n "$p" ] && kill "$p" 2>/dev/null; done; K=(); }

# reposo: dejar el sistema como esta
cap reposo
# compilacion: forks + CPU (una build lanza muchos procesos)
taskset -c 0 timeout $((DUR+6)) sha1sum /dev/zero >/dev/null 2>&1 & K+=("$!")
timeout $((DUR+6)) bash -c 'while :; do for i in $(seq 1 30); do /bin/true; done; done' >/dev/null 2>&1 & K+=("$!")
sleep 2; cap compilacion; stopk
# carga_intensiva: 2 CPU + disco sostenido
taskset -c 0 timeout $((DUR+6)) sha1sum /dev/zero >/dev/null 2>&1 & K+=("$!")
taskset -c 1 timeout $((DUR+6)) sha1sum /dev/zero >/dev/null 2>&1 & K+=("$!")
timeout $((DUR+6)) bash -c 'while :; do dd if=/dev/zero of=/tmp/cr_b bs=1M count=64 2>/dev/null; sync; done' >/dev/null 2>&1 & K+=("$!")
sleep 2; cap carga_intensiva; stopk
rm -f /tmp/cr_*
echo ">>> dataset real:"; sudo /usr/bin/homepulse --dataset-info "$DS" 2>/dev/null | tail -3
