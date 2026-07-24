#!/usr/bin/env bash
# Demo del cierre de lazo REAL (--apply) contra un SERVICIO TRANSITORIO aislado
# (no la sesion de login): el warden aisla al ofensor con cgroup CPUQuota y lo
# suelta al terminar. Seguro y reversible.
set -u
cd "$(dirname "$0")/.."
WPID=""
cleanup() {
    [ -n "$WPID" ] && sudo kill "$WPID" 2>/dev/null
    sudo systemctl stop warden-demo.service 2>/dev/null
}
trap cleanup INT TERM EXIT   # nunca dejar un warden --apply (root) ni el ofensor colgados
sudo truncate -s0 /var/lib/p5hrt/warden-audit.log 2>/dev/null
# ofensor periodico en warden-demo.service (system.slice), core 0
sudo systemd-run --unit=warden-demo --property=CPUAccounting=yes \
    taskset -c 0 bash "$(pwd)/scripts/periodic-proc.sh" 12.8 3 80 >/dev/null 2>&1
sleep 2
sudo timeout 95 /usr/bin/p5hrt-warden --apply --poll 5 --strength 10 --confidence 0.25 --quota 40 \
    >/tmp/warden-apply.log 2>&1 &
WPID=$!
applied=""
for i in $(seq 1 15); do
    sleep 5
    q=$(systemctl show warden-demo.service -p CPUQuotaPerSecUSec --value 2>/dev/null)
    if [ -n "$q" ] && [ "$q" != "infinity" ]; then
        applied="t~$((i*5+2))s: CPUQuotaPerSecUSec=$q"; break
    fi
done
echo "THROTTLE: ${applied:-NO aplicado en 75s}"
echo "cpu.max del scope: $(cat /sys/fs/cgroup/system.slice/warden-demo.service/cpu.max 2>/dev/null || echo n/a)"
# terminar el warden -> suelta todos los throttles (fail-open)
sudo kill "$WPID" 2>/dev/null; sleep 3
echo "tras cerrar el warden -> CPUQuota: $(systemctl show warden-demo.service -p CPUQuotaPerSecUSec --value 2>/dev/null)"
sudo systemctl stop warden-demo.service 2>/dev/null
echo "demo-apply terminado"
