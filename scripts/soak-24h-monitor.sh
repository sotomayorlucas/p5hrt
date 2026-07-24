#!/usr/bin/env bash
# Muestreador de estabilidad del soak de 24 h. Registra una fila por minuto con
# throughput, ocupacion de NPU, percentiles de latencia, RSS, temperatura y
# contadores, leidos del daemon instalado. Pensado para correr como servicio
# transitorio (systemd-run) para sobrevivir a la desconexion SSH.
set -u
SOCK="${SOCK:-/run/p5hrt/p5hrtd.sock}"
LOG="${LOG:-/var/lib/p5hrt/homepulse.eventlog}"
OUT="${OUT:-/var/lib/p5hrt/soak-24h.tsv}"
CTL="${CTL:-/usr/bin/p5hrtctl}"
MINUTES="${MINUTES:-1440}"

{
    echo "# soak 24h  inicio $(date -u +%FT%TZ)  socket ${SOCK}"
    printf 'min\tuptime_s\tfps\tnpu_pct\tp50_us\tp99_us\tmax_us\trss_kb\ttemp_c\tcompleted\tfailed\toverflow\n'
} >"$OUT"

for m in $(seq 0 "$MINUTES"); do
    mx="$("$CTL" --socket "$SOCK" metrics 2>/dev/null)"
    up=$(awk '/^uptime/{print $2}' <<<"$mx"); : "${up:=NA}"
    fps=$(awk '/^throughput/{print $3}' <<<"$mx"); : "${fps:=NA}"
    npu=$(awk '/^ocupacion NPU/{print $3}' <<<"$mx"); : "${npu:=NA}"
    p50=$(awk '/^latencia total/{print $4}' <<<"$mx"); : "${p50:=NA}"
    p99=$(awk '/^latencia total/{print $8}' <<<"$mx"); : "${p99:=NA}"
    mxl=$(awk '/^latencia total/{print $10}' <<<"$mx"); : "${mxl:=NA}"
    rss=$(awk '/^RSS daemon/{print $3}' <<<"$mx"); : "${rss:=NA}"
    comp=$(awk '/^completados/{print $2}' <<<"$mx"); : "${comp:=NA}"
    fail=$(awk '/^fallidos/{print $2}' <<<"$mx"); : "${fail:=NA}"
    ovf=$(awk '/^desborde/{s+=$3} END{print s+0}' <<<"$mx")
    temp=$(awk '{printf "%.1f",$1/1000}' /sys/class/thermal/thermal_zone0/temp 2>/dev/null); : "${temp:=NA}"
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
        "$m" "$up" "$fps" "$npu" "$p50" "$p99" "$mxl" "$rss" "$temp" "$comp" "$fail" "$ovf" >>"$OUT"
    [ "$m" -lt "$MINUTES" ] && sleep 60
done
echo "# fin $(date -u +%FT%TZ)" >>"$OUT"
