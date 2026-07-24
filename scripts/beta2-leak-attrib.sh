#!/usr/bin/env bash
# Atribuye el leak de churn: sigue descriptores (fd), regiones de memoria (maps)
# y RSS por sesion. Si crecen los fds -> leak nuestro (memfd/eventfd/socket sin
# cerrar). Si crece solo RSS/maps sin fds -> asignacion interna (probablemente
# HailoRT por configurar/desconfigurar el modelo en la VDevice).
set -u
cd "$(dirname "$0")/.."
DAEMON=./build/apps/daemon/p5hrtd
CLIENT=./build/apps/client/p5hrt-bench-client
SOCK=/tmp/p5hrt-leak.sock

pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK"
taskset -c 3 "$DAEMON" --socket "$SOCK" --models models/telemetry --affinity 3 >/tmp/leak-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
kill -0 "$DPID" 2>/dev/null || { echo "daemon no arranco"; cat /tmp/leak-daemon.log; exit 1; }

fds() { ls /proc/$DPID/fd 2>/dev/null | wc -l; }
maps() { wc -l < /proc/$DPID/maps 2>/dev/null; }
rss() { awk '/VmRSS/{print $2}' /proc/$DPID/status 2>/dev/null; }

printf "sesion   fds  maps  rss_kb\n"
printf "%6d  %4s  %4s  %s\n" 0 "$(fds)" "$(maps)" "$(rss)"
for i in $(seq 1 12); do
    "$CLIENT" --socket "$SOCK" --model telemetry-v1 --in-flight 1 --frames 1500 --warmup 50 --spin-us 0 >/dev/null 2>&1
    printf "%6d  %4s  %4s  %s\n" "$i" "$(fds)" "$(maps)" "$(rss)"
done
echo "--- ids reusados? (log del daemon) ---"
grep -c "sesion" /tmp/leak-daemon.log
grep "sesion [0-9]* abierta" /tmp/leak-daemon.log | grep -oE "sesion [0-9]+" | sort -u | head
kill $DPID 2>/dev/null; wait $DPID 2>/dev/null
