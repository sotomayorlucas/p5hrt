#!/usr/bin/env bash
set -u
cd "$(dirname "$0")/.."
trap 'kill $(jobs -p) 2>/dev/null' INT TERM EXIT  # no dejar el burner ni el warden colgados
sudo truncate -s0 /var/lib/p5hrt/warden-audit.log 2>/dev/null
sudo timeout 100 /usr/bin/p5hrt-warden --dry-run --poll 5 --strength 10 --confidence 0.25 \
    >/tmp/warden-stdout.log 2>&1 &
taskset -c 0 bash scripts/periodic-proc.sh 12.8 3 92 >/dev/null 2>&1 &
wait
echo "demo-warden terminado"
