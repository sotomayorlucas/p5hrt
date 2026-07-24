#!/usr/bin/env bash
# Demo end-to-end: carga de CPU periodica (12.8s) + cron-watch detectandola en la
# NPU via daemon. cron-watch corre como p5hrt (acceso al socket) con timeout.
set -u
cd "$(dirname "$0")/.."
sudo -u p5hrt timeout 118 /usr/bin/cron-watch --status /tmp/cron-detect.txt --update 5 \
    >/tmp/cron-watch.log 2>&1 &
bash scripts/periodic-load.sh 12.8 3 120 >/tmp/periodic-load.log 2>&1 &
wait
echo "demo terminado"
