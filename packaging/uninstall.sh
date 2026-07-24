#!/usr/bin/env bash
#
# Deshace lo que instala install.sh. Deja los datos de /var/lib/p5hrt salvo que
# se pase --purge, para no borrar el registro de eventos sin querer.
set -euo pipefail

bindir=/usr/bin
statedir=/var/lib/p5hrt
unitdir=/etc/systemd/system
user=p5hrt
purge=0
[ "${1:-}" = "--purge" ] && purge=1

if [ "$(id -u)" -ne 0 ]; then
    echo "uninstall.sh necesita root: usa sudo." >&2
    exit 1
fi

systemctl disable --now homepulse.service 2>/dev/null || true
systemctl disable --now p5hrtd.service 2>/dev/null || true
rm -f "${unitdir}/homepulse.service" "${unitdir}/p5hrtd.service"
systemctl daemon-reload

for b in p5hrtd homepulse p5hrt-bench-client p5hrtctl; do
    rm -f "${bindir}/${b}"
done

if [ "${purge}" -eq 1 ]; then
    rm -rf "${statedir}"
    if getent passwd "${user}" >/dev/null; then
        userdel "${user}" 2>/dev/null || true
    fi
    if getent group "${user}" >/dev/null; then
        groupdel "${user}" 2>/dev/null || true
    fi
    echo "Desinstalado y purgado (datos y usuario borrados)."
else
    echo "Desinstalado. Datos conservados en ${statedir} (usa --purge para borrarlos)."
fi
