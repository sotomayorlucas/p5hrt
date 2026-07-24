#!/usr/bin/env bash
#
# Instalación funcional de P5HRT + HomePulse en una Raspberry Pi limpia, para el
# criterio de Beta 1 (instala y arranca tras reiniciar). NO es el paquete Debian
# pulido -eso es el Release Candidate-: es lo mínimo para que el runtime y la
# aplicación corran como servicios del sistema y sobrevivan a un reinicio.
#
# Idempotente: se puede volver a lanzar para actualizar binarios o modelos.
# Sin contenedores, como manda el roadmap.
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${repo_root}/build"
models_src="${repo_root}/models/telemetry"

bindir=/usr/bin
statedir=/var/lib/p5hrt
unitdir=/etc/systemd/system
user=p5hrt

if [ "$(id -u)" -ne 0 ]; then
    echo "install.sh necesita root: usa sudo." >&2
    exit 1
fi

# 1. Usuario y grupo del sistema, sin shell ni home. El acceso al Hailo va por la
#    regla udev que deja /dev/hailo0 en 0666; no hace falta un grupo especial.
if ! getent group "${user}" >/dev/null; then
    groupadd --system "${user}"
fi
if ! getent passwd "${user}" >/dev/null; then
    useradd --system --gid "${user}" --no-create-home \
        --home-dir "${statedir}" --shell /usr/sbin/nologin "${user}"
fi

# 2. Binarios. Deben estar compilados (build/) antes de instalar.
for bin in apps/daemon/p5hrtd apps/homepulse/homepulse apps/client/p5hrt-bench-client \
    apps/client/p5hrtctl tools/p5hrt-top/p5hrt-top tools/p5hrt-web/p5hrt-web \
    tools/cron-watch/cron-watch tools/fft-probe/fft-probe tools/classify-probe/classify-probe \
    tools/warden/p5hrt-warden tools/anomaly-watch/anomaly-watch; do
    src="${build}/${bin}"
    if [ ! -x "${src}" ]; then
        echo "falta el binario ${src}. Compila primero: cmake --build build" >&2
        exit 1
    fi
    install -m 0755 "${src}" "${bindir}/$(basename "${bin}")"
done

# 3. Modelos: manifiestos + HEF. Se colocan en /var/lib para poder actualizarlos
#    sin reinstalar el daemon (criterio: actualizar el modelo no exige recompilar).
mkdir -p "${statedir}/models"
shopt -s nullglob
manifests=("${models_src}"/*.manifest)
hefs=("${models_src}"/*.hef)
if [ ${#manifests[@]} -eq 0 ] || [ ${#hefs[@]} -eq 0 ]; then
    echo "no hay modelos en ${models_src} (¿compilaste los HEF?)." >&2
    exit 1
fi
install -m 0644 "${manifests[@]}" "${hefs[@]}" "${statedir}/models/"
chown -R "${user}:${user}" "${statedir}"

# 4. Unidades systemd.
install -m 0644 "${repo_root}/packaging/systemd/p5hrtd.service" "${unitdir}/"
install -m 0644 "${repo_root}/packaging/systemd/homepulse.service" "${unitdir}/"
install -m 0644 "${repo_root}/packaging/systemd/p5hrt-web.service" "${unitdir}/"
install -m 0644 "${repo_root}/packaging/systemd/p5hrt-cron.service" "${unitdir}/"
install -m 0644 "${repo_root}/packaging/systemd/p5hrt-warden.service" "${unitdir}/"
install -m 0644 "${repo_root}/packaging/systemd/p5hrt-anomaly.service" "${unitdir}/"
systemctl daemon-reload

# 5. Habilitar para el arranque y lanzar ahora.
systemctl enable --now p5hrtd.service
systemctl enable --now homepulse.service
systemctl enable --now p5hrt-web.service
systemctl enable --now p5hrt-cron.service
systemctl enable --now p5hrt-anomaly.service
# El warden arranca en ADVISOR/dry-run (solo logea). Cerrar el lazo (--apply) es
# una decision explicita del operador: editar p5hrt-warden.service.
systemctl enable --now p5hrt-warden.service

echo
echo "Instalado. Estado:"
systemctl --no-pager --lines=0 status p5hrtd.service homepulse.service p5hrt-web.service || true
echo
echo "Panel web:  http://<IP-de-la-Pi>:8080"
echo "TUI:        p5hrt-top   (por SSH)"
echo "Registro de eventos: ${statedir}/homepulse.eventlog"
echo "Vuélcalo con:  p5hrtctl metrics   y   homepulse --dump-log ${statedir}/homepulse.eventlog"
