#!/usr/bin/env bash
# Prueba on-device: dos clientes, cada uno con varios trabajos en vuelo, contra
# el daemon multimodelo. Valida el rebinding por solicitud (token = slot).
set -u
cd "$(dirname "$0")/.."

DAEMON=./build/apps/daemon/p5hrtd
BENCH=./build/apps/client/p5hrt-bench-client
SOCK=/tmp/p5hrt-mm-inflight.sock
LOG=/tmp/mm-inflight.log
IF=${IF:-3}
ITERS=${ITERS:-4000}

pkill -f "$DAEMON" 2>/dev/null
sleep 1
rm -f "$SOCK" "$LOG"

stdbuf -oL -eL "$DAEMON" --socket "$SOCK" --models models/telemetry >"$LOG" 2>&1 &
DPID=$!

for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
if [ ! -S "$SOCK" ]; then
    echo "el daemon no abrio el socket"; cat "$LOG"; kill "$DPID" 2>/dev/null; exit 1
fi

"$BENCH" --socket "$SOCK" --model telemetry-v1 --in-flight "$IF" --frames "$ITERS" >/tmp/c1.txt 2>&1 &
P1=$!
sleep 0.2
"$BENCH" --socket "$SOCK" --model telemetry-b --in-flight "$IF" --frames "$ITERS" >/tmp/c2.txt 2>&1 &
P2=$!

wait "$P1"; RC1=$?
wait "$P2"; RC2=$?

echo "=== cliente 1 telemetry   (rc=$RC1) ==="; cat /tmp/c1.txt
echo "=== cliente 2 telemetry-b (rc=$RC2) ==="; cat /tmp/c2.txt

kill "$DPID" 2>/dev/null
wait "$DPID" 2>/dev/null
echo "=== daemon (cola) ==="; tail -12 "$LOG"
exit $(( RC1 | RC2 ))
