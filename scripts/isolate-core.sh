#!/usr/bin/env bash
# F3 (RC): aisla un core (por defecto el 3, el de despacho del daemon) del
# scheduler del SO, para blindar el path latency-critico de la contencion de CPU
# -los escenarios +cpu del arnes mostraron que el tail lo gobierna el scheduler de
# Linux, no HailoRT-. Edita cmdline.txt con backup + idempotencia + validacion.
#
# REQUIERE REBOOT y es una decision EXPLICITA del operador: no lo corre el
# despliegue automatico (una cmdline.txt rota impide arrancar). Reversible con el
# backup que deja.
set -euo pipefail
CORE="${1:-3}"

CMD=""
for c in /boot/firmware/cmdline.txt /boot/cmdline.txt; do
    [ -f "$c" ] && CMD="$c" && break
done
[ -n "$CMD" ] || { echo "no encuentro cmdline.txt (/boot/firmware o /boot)"; exit 1; }
[ "$(id -u)" -eq 0 ] || { echo "necesita root: sudo $0 [core]"; exit 1; }

if grep -qw "isolcpus=${CORE}" "$CMD"; then
    echo "el core ${CORE} ya esta aislado en ${CMD} (nada que hacer)."
    exit 0
fi
if grep -q "isolcpus=" "$CMD"; then
    echo "AVISO: ya hay un isolcpus= distinto en ${CMD}; revisa a mano:"
    grep -o "isolcpus=[^ ]*" "$CMD"
    exit 1
fi

bak="${CMD}.p5hrt.bak.$(date +%s 2>/dev/null || echo bak)"
cp -a "$CMD" "$bak"

# cmdline.txt es UNA sola linea: se anexa al final de esa linea (no una linea nueva).
add="isolcpus=${CORE} nohz_full=${CORE} rcu_nocbs=${CORE}"
sed -i "1 s|\$| ${add}|" "$CMD"

# sanidad: sigue siendo una sola linea no vacia y contiene lo anadido; si no, revertir.
if [ "$(wc -l < "$CMD")" -gt 1 ] || ! grep -qw "isolcpus=${CORE}" "$CMD"; then
    echo "edicion invalida; restaurando backup"
    cp -a "$bak" "$CMD"
    exit 1
fi

echo "aislado el core ${CORE}. cmdline.txt ahora:"
cat "$CMD"
echo
echo ">>> REINICIA para activar:  sudo reboot"
echo ">>> Opcional tras el reboot: fijar 'CPUAffinity=${CORE}' en p5hrtd.service para"
echo "    confinar TODO el daemon al core aislado (hoy solo el hilo de despacho, via --affinity ${CORE})."
echo ">>> Revertir:  sudo cp -a '${bak}' '${CMD}' && sudo reboot"
