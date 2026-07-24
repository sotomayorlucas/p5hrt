#!/usr/bin/env bash
# Knobs de carga para el arnes de estres (Feature C). Se sourcea desde
# stress-matrix.sh. Cada stressor es timeout-bounded y su PID se registra en el
# array KIDS para matarlo por PID (nunca pkill: gotcha 144 de la Bash tool).
#
# Requiere del que sourcea: SOCK, BURN_SECS, LOAD_CORES (array), BENCH, y KIDS=().

read_temp() {  # grados C de la zona termica 0
    awk '{printf "%.1f", $1/1000.0}' /sys/class/thermal/thermal_zone0/temp 2>/dev/null || echo 0
}

cpu_burn() {  # quema un core hasta BURN_SECS. $1 = core
    taskset -c "$1" timeout "$BURN_SECS" sha1sum /dev/zero >/dev/null 2>&1 &
    KIDS+=("$!")
}

extra_client() {  # cliente de inferencia extra sobre el daemon. $1=modelo $2=in-flight $3=core
    taskset -c "$3" "$BENCH" --socket "$SOCK" --model "$1" --in-flight "$2" \
        --duration "$BURN_SECS" --warmup 0 --spin-us 600 --priority 2 >/dev/null 2>&1 &
    KIDS+=("$!")
}

reap_kids() {  # mata por PID todos los stressors de la celda y espera
    local p
    for p in "${KIDS[@]:-}"; do [ -n "$p" ] && kill "$p" 2>/dev/null; done
    for p in "${KIDS[@]:-}"; do [ -n "$p" ] && wait "$p" 2>/dev/null; done
    KIDS=()
}

# --- escenarios: cada uno arranca sus stressors (cores 0,1 = carga; 2 = critico;
#     3 = despacho del daemon). El cliente critico se mide fuera, en el driver. ---
s_baseline() { :; }
s_fft()   { extra_client fft-long 1 "${LOAD_CORES[0]}"; }
s_dual1() { extra_client telemetry-dual 2 "${LOAD_CORES[0]}"; }
s_dual3() { extra_client telemetry-dual 2 "${LOAD_CORES[0]}"
            extra_client telemetry-dual 2 "${LOAD_CORES[1]}"
            extra_client telemetry-dual 2 "${LOAD_CORES[0]}"; }
s_cpu2()  { cpu_burn "${LOAD_CORES[0]}"; cpu_burn "${LOAD_CORES[1]}"; }
# Satura carga + critico (0,1,2) pero DEJA LIBRE el core de despacho (3): quemar el
# despacho midiria otra cosa y rompe la comparabilidad con el resto de celdas.
s_cpu3()  { cpu_burn 0; cpu_burn 1; cpu_burn 2; }
s_mixed() { extra_client fft-long 1 "${LOAD_CORES[0]}"
            extra_client telemetry-dual 2 "${LOAD_CORES[1]}"
            cpu_burn "${LOAD_CORES[0]}"; cpu_burn "${LOAD_CORES[1]}"; }
