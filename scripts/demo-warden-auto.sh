#!/usr/bin/env bash
# Demo del LAZO AUTONOMO SEGURO (--auto): carga periodica aislada -> cron-watch la
# detecta -> warden --auto la throttlea -> VERIFICA que la fuerza cayo (o revierte).
set -u
trap 'sudo kill ${WPID:-0} 2>/dev/null; sudo systemctl stop warden-demo.service 2>/dev/null' INT TERM EXIT
cd "$(dirname "$0")/.."
sudo truncate -s0 /var/lib/p5hrt/warden-audit.log 2>/dev/null
# ofensor periodico (rafaga cada 12.8s) en un servicio transitorio aislado
sudo systemd-run --unit=warden-demo --property=CPUAccounting=yes \
    taskset -c 0 bash "$(pwd)/scripts/periodic-proc.sh" 12.8 3 130 >/dev/null 2>&1
sleep 2
# warden autonomo: actua y verifica
sudo timeout 125 /usr/bin/p5hrt-warden --auto --poll 5 --strength 10 --confidence 0.25 \
    --quota 40 --verify-cycles 3 --cooldown 60 >/tmp/warden-auto.log 2>&1 &
WPID=$!
# esperar a que cron-watch llene su ventana (~51s) + detecte + el warden actue + verifique
for i in $(seq 1 20); do
    sleep 6
    grep -qE "AUTO: aislado|VERIFICADO|REVERT" /var/lib/p5hrt/warden-audit.log 2>/dev/null && \
      grep -qE "VERIFICADO|REVERT" /var/lib/p5hrt/warden-audit.log 2>/dev/null && break
done
echo "=== decision del lazo autonomo ==="
sudo grep -E "AUTO: aislado|VERIFICADO|REVERT" /var/lib/p5hrt/warden-audit.log 2>/dev/null | tail -4
echo "=== CPUQuota aplicada al ofensor? ==="
systemctl show warden-demo.service -p CPUQuotaPerSecUSec --value 2>/dev/null
sudo kill "$WPID" 2>/dev/null; sleep 2
sudo systemctl stop warden-demo.service 2>/dev/null
echo "demo-auto terminado"
