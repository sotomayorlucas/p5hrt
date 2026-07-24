#!/usr/bin/env bash
# Verifica que las conexiones de control (p5hrtctl connect+query+disconnect) ya
# no fugan: churn de N conexiones, siguiendo RSS e hilos del daemon.
set -u
cd "$(dirname "$0")/.."
DAEMON=./build/apps/daemon/p5hrtd
CTL=./build/apps/client/p5hrtctl
SOCK=/tmp/p5hrt-churn.sock
N="${N:-80}"

pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK"
"$DAEMON" --socket "$SOCK" --models models/telemetry >/tmp/churn-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
kill -0 "$DPID" 2>/dev/null || { echo "daemon no arranco"; cat /tmp/churn-daemon.log; exit 1; }

rss(){ awk '/VmRSS/{print $2}' /proc/$DPID/status; }
thr(){ awk '/Threads/{print $2}' /proc/$DPID/status; }
"$CTL" --socket "$SOCK" metrics >/dev/null 2>&1   # 1a conexion (asienta)
printf "conexion  rss_kb  hilos\n"
printf "%8d  %6s  %s\n" 0 "$(rss)" "$(thr)"
for i in $(seq 1 "$N"); do
    "$CTL" --socket "$SOCK" metrics >/dev/null 2>&1
    if [ $((i % 10)) -eq 0 ]; then printf "%8d  %6s  %s\n" "$i" "$(rss)" "$(thr)"; fi
done
kill "$DPID" 2>/dev/null; wait "$DPID" 2>/dev/null
