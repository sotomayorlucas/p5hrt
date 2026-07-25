#!/usr/bin/env bash
# F2 (RC): construye el paquete Debian nativo de P5HRT + HomePulse, reemplazando el
# install.sh funcional. Ensambla el arbol (binarios + modelos + unidades systemd),
# escribe control y los scripts de mantenedor -crean el usuario del sistema y
# habilitan los servicios- y llama a dpkg-deb. Sin contenedores. arm64 (Pi 5).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
build="${here}/build"
models_src="${here}/models/telemetry"
ver="${P5HRT_VERSION:-2.0.0}"
arch="$(dpkg --print-architecture)"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
out="${here}/packaging/deb/p5hrt_${ver}_${arch}.deb"

install -d "${stage}/usr/bin" "${stage}/var/lib/p5hrt/models" \
    "${stage}/lib/systemd/system" "${stage}/DEBIAN"

bins=(apps/daemon/p5hrtd apps/homepulse/homepulse apps/client/p5hrt-bench-client
      apps/client/p5hrtctl tools/p5hrt-top/p5hrt-top tools/p5hrt-web/p5hrt-web
      tools/cron-watch/cron-watch tools/fft-probe/fft-probe tools/classify-probe/classify-probe
      tools/warden/p5hrt-warden tools/anomaly-watch/anomaly-watch)
for b in "${bins[@]}"; do
    [ -x "${build}/${b}" ] || { echo "falta ${build}/${b} (compila: cmake --build build)"; exit 1; }
    install -m 0755 "${build}/${b}" "${stage}/usr/bin/$(basename "$b")"
done

# modelos: cada manifiesto y su HEF referenciado
shopt -s nullglob
for m in "${models_src}"/*.manifest; do
    install -m 0644 "$m" "${stage}/var/lib/p5hrt/models/"
    hef=$(awk -F'=' '/^hef/{gsub(/ /,"",$2);print $2}' "$m")
    [ -f "${models_src}/${hef}" ] && install -m 0644 "${models_src}/${hef}" "${stage}/var/lib/p5hrt/models/"
done

for s in p5hrtd homepulse p5hrt-web p5hrt-cron p5hrt-warden p5hrt-anomaly; do
    install -m 0644 "${here}/packaging/systemd/${s}.service" "${stage}/lib/systemd/system/"
done

size_kb=$(du -sk "$stage" | cut -f1)

cat > "${stage}/DEBIAN/control" <<CTL
Package: p5hrt
Version: ${ver}
Architecture: ${arch}
Maintainer: P5HRT <p5hrt@localhost>
Installed-Size: ${size_kb}
Depends: systemd, adduser
Recommends: hailort
Section: misc
Priority: optional
Description: Runtime de inferencia local para Raspberry Pi 5 + Hailo-8L
 Runtime C++ que exprime el NPU Hailo-8L: clasificador de telemetria con
 auto-rollback, deteccion de periodicidades (FFT en NPU), deteccion de novedad
 (autoencoder), motor closed-loop (advisor) y panel web. Sin contenedores.
CTL

# manifiestos como conffiles: el operador puede ajustarlos sin que se pisen
for m in "${stage}"/var/lib/p5hrt/models/*.manifest; do
    echo "/var/lib/p5hrt/models/$(basename "$m")"
done > "${stage}/DEBIAN/conffiles"

cat > "${stage}/DEBIAN/postinst" <<'POST'
#!/bin/sh
set -e
if ! getent group p5hrt >/dev/null; then addgroup --system p5hrt; fi
if ! getent passwd p5hrt >/dev/null; then
    adduser --system --ingroup p5hrt --no-create-home --home /var/lib/p5hrt \
        --shell /usr/sbin/nologin p5hrt
fi
chown -R p5hrt:p5hrt /var/lib/p5hrt 2>/dev/null || true
if [ -d /run/systemd/system ]; then
    systemctl daemon-reload || true
    for s in p5hrtd homepulse p5hrt-web p5hrt-cron p5hrt-anomaly p5hrt-warden; do
        systemctl enable --now "${s}.service" || true
    done
fi
exit 0
POST

cat > "${stage}/DEBIAN/prerm" <<'PRE'
#!/bin/sh
set -e
if [ -d /run/systemd/system ]; then
    for s in p5hrt-warden p5hrt-anomaly p5hrt-cron p5hrt-web homepulse p5hrtd; do
        systemctl disable --now "${s}.service" || true
    done
fi
exit 0
PRE

cat > "${stage}/DEBIAN/postrm" <<'RM'
#!/bin/sh
set -e
if [ -d /run/systemd/system ]; then systemctl daemon-reload || true; fi
if [ "$1" = "purge" ]; then
    deluser --system p5hrt >/dev/null 2>&1 || true
    rm -rf /var/lib/p5hrt
fi
exit 0
RM
chmod 0755 "${stage}/DEBIAN/postinst" "${stage}/DEBIAN/prerm" "${stage}/DEBIAN/postrm"

dpkg-deb --root-owner-group --build "$stage" "$out" >/dev/null
echo "paquete: $out"
dpkg-deb --info "$out" | grep -E "Package|Version|Architecture|Installed-Size|Depends"
echo "--- contenido ---"
dpkg-deb --contents "$out" | awk '{print $NF}' | grep -E "bin/|\.service|\.manifest|\.hef" | sed 's#^\./##' | sort
