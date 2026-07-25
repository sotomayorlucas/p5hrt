#!/usr/bin/env bash
# F1 (RC): captura los modos que faltaban para el dataset final del AE. Los
# inducers viables sin internet: escaneo (conexiones a localhost -> tcp_conn, lo
# que daba el falso positivo del AE), red modesta (ping al gateway), disco+fork
# (actualizacion) y una mezcla (desconocido). Se anexa al mismo real.p5ds.
set -u
trap 'kill $(jobs -p) 2>/dev/null; rm -f /tmp/cm_*' INT TERM EXIT
DS="${1:-/var/lib/p5hrt/real.p5ds}"
DUR="${2:-80}"
GW="192.168.1.1"
K=()
cap(){ echo ">>> '$1' ${DUR}s"; sudo /usr/bin/homepulse --record "$DS" --label "$1" --duration "$DUR" 2>/dev/null | tail -1; }
stopk(){ for p in "${K[@]:-}"; do [ -n "$p" ] && kill "$p" 2>/dev/null; done; K=(); }

# escaneo: tormenta de conexiones a localhost (tcp_conn, ctxt)
timeout $((DUR+6)) bash -c 'while :; do for p in $(seq 1 80); do exec 3<>/dev/tcp/127.0.0.1/8080 2>/dev/null; exec 3>&-; done; done' >/dev/null 2>&1 & K+=("$!")
sleep 2; cap escaneo; stopk
# descarga / transferencia: trafico de red real al gateway (net_rx/tx)
[ -n "$GW" ] && { sudo timeout $((DUR+6)) ping -i 0.006 "$GW" >/dev/null 2>&1 & K+=("$!"); }
sleep 2; cap descarga; stopk
[ -n "$GW" ] && { sudo timeout $((DUR+6)) ping -i 0.006 "$GW" >/dev/null 2>&1 & K+=("$!"); }
timeout $((DUR+6)) bash -c 'while :; do dd if=/dev/zero of=/tmp/cm_t bs=256k count=40 2>/dev/null; done' >/dev/null 2>&1 & K+=("$!")
sleep 2; cap transferencia; stopk
# actualizacion: disco + forks + cpu (mezcla tipo apt)
timeout $((DUR+6)) bash -c 'while :; do dd if=/dev/zero of=/tmp/cm_u bs=1M count=64 2>/dev/null; sync; for i in $(seq 1 15); do /bin/true; done; done' >/dev/null 2>&1 & K+=("$!")
sleep 2; cap actualizacion; stopk
# desconocido: mezcla difusa (cpu + conexiones + disco a rafagas)
taskset -c 0 timeout $((DUR+6)) sha1sum /dev/zero >/dev/null 2>&1 & K+=("$!")
timeout $((DUR+6)) bash -c 'while :; do for p in $(seq 1 20); do exec 3<>/dev/tcp/127.0.0.1/8080 2>/dev/null; exec 3>&-; done; dd if=/dev/zero of=/tmp/cm_d bs=512k count=10 2>/dev/null; done' >/dev/null 2>&1 & K+=("$!")
sleep 2; cap desconocido; stopk
rm -f /tmp/cm_*
echo ">>> dataset ampliado:"; sudo /usr/bin/homepulse --dataset-info "$DS" 2>/dev/null | tail -11
