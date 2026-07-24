#!/usr/bin/env bash
# Valida anomaly-watch: tras el warmup (baseline del idle real), inyecta una
# COMBINACION novel de recursos (CPU + fork churn + disco a la vez, que ningun
# estado normal presenta) y comprueba que el MSE del autoencoder se dispara.
set -u
trap 'kill $(jobs -p) 2>/dev/null; rm -f /tmp/anom.bin' INT TERM EXIT
show() { sudo sed -n '2p' /var/lib/p5hrt/anomaly.txt 2>/dev/null; }
echo "esperando warmup (~38s)..."; sleep 38
echo "IDLE  -> $(show)"
echo "inyectando anomalia (18s)..."
taskset -c 0 timeout 18 sha1sum /dev/zero >/dev/null 2>&1 &
taskset -c 1 timeout 18 sha1sum /dev/zero >/dev/null 2>&1 &
timeout 18 bash -c 'while :; do for i in $(seq 1 30); do /bin/true; done; done' >/dev/null 2>&1 &
timeout 18 bash -c 'while :; do dd if=/dev/zero of=/tmp/anom.bin bs=1M count=40 2>/dev/null; sync; done' >/dev/null 2>&1 &
sleep 15
echo "CARGA -> $(show)"
wait; rm -f /tmp/anom.bin; sleep 9
echo "POST  -> $(show)"
