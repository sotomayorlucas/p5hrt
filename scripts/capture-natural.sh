#!/usr/bin/env bash
# Paso 0b de la línea de predicción: captura CONTINUA con transiciones.
#
# real.p5ds sólo tiene modos estacionarios inducidos (sin transiciones), así que
# no sirve para medir si los CAMBIOS son predecibles. Esto graba una sola serie
# larga mientras un escenario lanza cargas REALES con estructura causal propia
# (una compilación real, una secuencia tipo apt red->disco->forks) separadas por
# huecos aleatorios, más un job periódico real cada 30 s (tipo cron). Cada
# episodio queda con su marca de tiempo en el log, para analizar las transiciones.
#
# Uso: scripts/capture-natural.sh [salida.p5ds] [minutos] [semilla]
set -u
OUT="${1:-models/telemetry/natural.p5ds}"
MIN="${2:-30}"
SEED="${3:-1}"
DUR=$((MIN * 60))
GW="$(ip route | awk '/^default/{print $3; exit}')"
LOG="${OUT%.p5ds}.episodes.log"
WORK="$(mktemp -d -p /var/tmp)"  # /tmp es tmpfs: el disco tiene que ser real
trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$WORK"' INT TERM EXIT
RANDOM=$SEED
here="$(cd "$(dirname "$0")/.." && pwd)"

rm -f "$OUT"
: > "$LOG"
mark(){ echo "$(date +%s.%N) $*" >> "$LOG"; }

# Grabación continua (sin daemon; la etiqueta no importa para predecir).
/usr/bin/homepulse --record "$OUT" --label desconocido --duration "$DUR" >/dev/null 2>&1 &
REC=$!
mark start

# Job periódico real cada 30 s: hashea las librerías del sistema unos segundos.
( while :; do sleep 30; mark cron; find /usr/lib -name '*.so*' -size +100k 2>/dev/null \
    | head -150 | xargs -r sha1sum >/dev/null 2>&1; done ) &

ep_build(){   # compilación real: configuración (forks/disco) y luego CPU
    rm -rf "$WORK/b"
    cmake -S "$here" -B "$WORK/b" -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1
    ninja -C "$WORK/b" -j4 >/dev/null 2>&1
}
ep_apt(){     # tipo apt: "descarga" (red) -> "desempaquetado" (disco) -> "configuración" (forks)
    timeout 20 ping -i 0.01 "$GW" >/dev/null 2>&1
    for i in $(seq 1 6); do dd if=/dev/zero of="$WORK/pkg$i" bs=1M count=48 conv=fsync 2>/dev/null; done
    for i in $(seq 1 400); do /bin/true; done
    rm -f "$WORK"/pkg*
}
ep_scan(){    # tormenta de conexiones a localhost
    timeout $((10 + RANDOM % 20)) bash -c 'while :; do exec 3<>/dev/tcp/127.0.0.1/8080 2>/dev/null; exec 3>&-; done' >/dev/null 2>&1
}
ep_crunch(){  # CPU sostenida en 1-3 núcleos
    local n=$((1 + RANDOM % 3)) t=$((15 + RANDOM % 45))
    local pids=()
    for i in $(seq 1 $n); do timeout "$t" sha1sum /dev/zero >/dev/null 2>&1 & pids+=($!); done
    wait "${pids[@]}"  # sólo estos: un wait a secas esperaría al bucle del cron
}

EPS=(ep_build ep_apt ep_scan ep_crunch)
END=$(( $(date +%s) + DUR - 20 ))
while [ "$(date +%s)" -lt "$END" ] && kill -0 "$REC" 2>/dev/null; do
    gap=$((20 + RANDOM % 100))
    mark idle "$gap"; sleep "$gap"
    [ "$(date +%s)" -ge "$END" ] && break
    ep=${EPS[$((RANDOM % ${#EPS[@]}))]}
    mark "$ep" begin; "$ep"; mark "$ep" end
done
wait "$REC"
mark stop
echo "captura: $OUT  episodios: $LOG"
grep -c begin "$LOG" | xargs echo "episodios lanzados:"
