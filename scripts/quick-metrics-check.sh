#!/usr/bin/env bash
set -u
cd "$(dirname "$0")/.."
DAEMON=./build/apps/daemon/p5hrtd
HP=./build/apps/homepulse/homepulse
CTL=./build/apps/client/p5hrtctl
SOCK=/tmp/p5hrt-metrics.sock
pkill -f "$DAEMON" 2>/dev/null; sleep 1; rm -f "$SOCK"
stdbuf -oL "$DAEMON" --socket "$SOCK" --models models/telemetry >/tmp/metrics-daemon.log 2>&1 &
DPID=$!
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
"$HP" --socket "$SOCK" --model telemetry-v1 --stress --duration 4 >/dev/null 2>&1 &
HPID=$!
sleep 2
echo "=== p5hrtctl metrics ==="
"$CTL" --socket "$SOCK" metrics 2>&1
wait "$HPID" 2>/dev/null
kill "$DPID" 2>/dev/null; wait "$DPID" 2>/dev/null
