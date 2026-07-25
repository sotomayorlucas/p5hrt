#!/usr/bin/env bash
# Feature C - Inyeccion de estres y telemetria extrema.
#
# Mide la degradacion del p99 de un cliente CRITICO de inferencia (surrogate de
# HomePulse, in-flight 1, prioridad alta) bajo carga artificial creciente sobre el
# scheduler multiplexado del daemon. Arranca un daemon p5hrtd PRIVADO en /tmp para
# no tocar produccion y ser reproducible (--affinity al core de despacho). Un trap
# SIEMPRE restaura el stack instalado, incluso si el driver muere a media.
#
# Cores: 3=despacho (daemon), 2=critico, 0/1=carga. Sin isolcpus en la Pi 5, asi
# que se registra la temperatura por celda (el throttling termico es confounder).
set -u

cd "$(dirname "$0")/.."
HERE="$(pwd)"
BENCH="${HERE}/build/apps/client/p5hrt-bench-client"
DAEMON="${HERE}/build/apps/daemon/p5hrtd"
SOCK=/tmp/p5hrt-stress.sock
RESULTS="${RESULTS:-/tmp/p5hrt-stress}"
MODELS=/var/lib/p5hrt/models
DUR="${DUR:-12}"          # segundos de medicion del critico por celda
REPS="${REPS:-2}"
BURN_SECS=$((DUR + 4))    # los stressors viven un poco mas que la medicion
LOAD_CORES=(0 1)
CRIT_CORE=2
DISP_CORE=3
DPID=""
KIDS=()
DRY_RUN=0
[ "${1:-}" = "--dry-run" ] && DRY_RUN=1

# shellcheck source=scripts/lib/stress-knobs.sh
source "${HERE}/scripts/lib/stress-knobs.sh"

GOV_PATH=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
GOV_ORIG="$(cat "$GOV_PATH" 2>/dev/null || echo unknown)"

cleanup() {
    trap - EXIT INT TERM
    # El dry-run no toca nada: no ejecutar efectos privilegiados de teardown.
    [ "$DRY_RUN" = 1 ] && return
    echo ">>> teardown: matando stressors, parando daemon privado, restaurando stack..."
    reap_kids
    if [ -n "$DPID" ]; then
        kill "$DPID" 2>/dev/null
        for _ in $(seq 1 30); do kill -0 "$DPID" 2>/dev/null || break; sleep 0.1; done
        kill -9 "$DPID" 2>/dev/null # si sigue vivo, no colgar el teardown
        wait "$DPID" 2>/dev/null
    fi
    rm -f "$SOCK"
    [ "$GOV_ORIG" != unknown ] && echo "$GOV_ORIG" | sudo tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor >/dev/null 2>&1
    sudo systemctl start p5hrtd 2>/dev/null; sleep 1
    sudo systemctl start homepulse p5hrt-cron p5hrt-anomaly p5hrt-warden 2>/dev/null
    echo ">>> stack de produccion: $(systemctl is-active p5hrtd homepulse p5hrt-cron 2>/dev/null | paste -sd' ')"
}
trap cleanup EXIT INT TERM

# --- escenarios (nombre + funcion de setup + descripcion) ---
SCENARIOS=(
    "baseline|s_baseline|critico solo"
    "+fft|s_fft|+1 cliente fft-long (modelo grande)"
    "+dual1|s_dual1|+1 cliente dual in-flight 2"
    "+dual3|s_dual3|+3 clientes dual (cola profunda)"
    "+cpu2|s_cpu2|+2 cores quemando (0,1; critico libre)"
    "+cpu3|s_cpu3|+3 cores quemando (0,1,2 incl critico; despacho libre)"
    "+mixed|s_mixed|fft + dual + 2 cores CPU"
)

if [ "$DRY_RUN" = 1 ]; then
    echo "=== PLAN (dry-run) ==="
    echo "daemon privado: taskset -c $DISP_CORE $DAEMON --socket $SOCK --models $MODELS --affinity $DISP_CORE --max-in-flight 8"
    echo "critico: taskset -c $CRIT_CORE $BENCH --model telemetry-dual --in-flight 1 --duration $DUR --priority 8 --json"
    echo "cores: despacho=$DISP_CORE critico=$CRIT_CORE carga=${LOAD_CORES[*]} | DUR=${DUR}s REPS=$REPS"
    printf '%s\n' "${SCENARIOS[@]}" | awk -F'|' '{printf "  %-9s %s\n",$1,$3}'
    exit 0
fi

for b in "$BENCH" "$DAEMON"; do
    [ -x "$b" ] || { echo "falta $b (compila: cmake --build build)"; exit 1; }
done
mkdir -p "$RESULTS"
TSV="${RESULTS}/matrix.tsv"

echo ">>> gobernador a performance, parando stack de produccion para liberar el Hailo..."
echo performance | sudo tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor >/dev/null 2>&1
sudo systemctl stop homepulse p5hrt-cron p5hrtd 2>/dev/null
sleep 1
rm -f "$SOCK"
taskset -c "$DISP_CORE" "$DAEMON" --socket "$SOCK" --models "$MODELS" --affinity "$DISP_CORE" \
    --max-in-flight 8 >"${RESULTS}/daemon.log" 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
kill -0 "$DPID" 2>/dev/null || { echo "el daemon privado no arranco"; cat "${RESULTS}/daemon.log"; exit 1; }
echo ">>> daemon privado PID $DPID en $SOCK"

commit="$(git rev-parse --short HEAD 2>/dev/null || echo '?')"
{
  echo "# stress-matrix  commit=$commit  gov=performance  cores(disp=$DISP_CORE crit=$CRIT_CORE load=${LOAD_CORES[*]})  DUR=${DUR}s  REPS=$REPS  modelo=telemetry-dual"
  printf "%-9s %8s %8s %8s %8s %8s %6s %6s %6s\n" escenario p50_us p99_us max_us dev_p99 fps failed tempC infl
} | tee "$TSV"

base_p99=""
for sc in "${SCENARIOS[@]}"; do
    name="${sc%%|*}"; rest="${sc#*|}"; fn="${rest%%|*}"
    best_p99=1e18; row_p50=NA; row_max=NA; row_dev=NA; row_fps=NA; row_temp=NA; cell_failed=0; got_valid=0
    for rep in $(seq 1 "$REPS"); do
        KIDS=()
        "$fn"                       # arranca stressors de la celda
        sleep 1                     # settle
        out="${RESULTS}/${name//+/plus}.${rep}.json"
        taskset -c "$CRIT_CORE" "$BENCH" --socket "$SOCK" --model telemetry-dual --in-flight 1 \
            --duration "$DUR" --warmup 300 --spin-us 600 --priority 8 --json \
            >"$out" 2>/dev/null
        temp="$(read_temp)"
        reap_kids
        sleep 1
        # parsear json de esta rep; quedarnos con la MEJOR (menor p99) de las reps
        read p50 p99 mx devp99 fps failed < <(python3 - "$out" <<'PY'
import json,sys
try:
    d=json.load(open(sys.argv[1]))
    l=d["latency_us"]; dv=d["device_us"]
    print(l["p50"], l["p99"], l["max"], dv["p99"], d["fps"], d["failed"])
except Exception:
    print("NA NA NA NA NA NA")
PY
)
        [ "$p99" = NA ] && continue
        got_valid=1
        # sumar los fallos de TODAS las reps (no enmascarar los de las reps no elegidas)
        case "$failed" in '' | *[!0-9]*) : ;; *) cell_failed=$((cell_failed + failed)) ;; esac
        if awk "BEGIN{exit !($p99 < $best_p99)}"; then
            best_p99="$p99"; row_p50="$p50"; row_max="$mx"; row_dev="$devp99"; row_fps="$fps"; row_temp="$temp"
        fi
    done
    if [ "$got_valid" = 0 ]; then
        echo "  WARN: escenario $name sin rep valida (todas NA)" >&2
        printf "%-9s %8s %8s %8s %8s %8s %6s %6s %6s\n" "$name" NA NA NA NA NA "$cell_failed" NA NA | tee -a "$TSV"
        continue
    fi
    [ -z "$base_p99" ] && base_p99="$best_p99"
    infl="$(awk "BEGIN{printf \"%.2f\", $best_p99/$base_p99}")"
    printf "%-9s %8s %8s %8s %8s %8s %6s %6s %5sx\n" \
        "$name" "$row_p50" "$best_p99" "$row_max" "$row_dev" "$row_fps" "$cell_failed" "$row_temp" "$infl" | tee -a "$TSV"
done

echo
echo ">>> matriz en $TSV"
