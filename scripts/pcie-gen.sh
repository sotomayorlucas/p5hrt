#!/usr/bin/env bash
#
# Cambia la generacion PCIe declarada en config.txt para el experimento
# obligatorio de MVP 0 (Gen 2 frente a Gen 3).
#
# config.txt es un fichero de arranque: una edicion mala deja la Pi sin
# arrancar. Por eso el guion hace copia de seguridad, muestra el cambio y no
# escribe nada sin --yes.
#
#   scripts/pcie-gen.sh status
#   scripts/pcie-gen.sh set 2          # muestra el cambio y no lo aplica
#   scripts/pcie-gen.sh set 2 --yes    # lo aplica
#   scripts/pcie-gen.sh restore        # vuelve a la ultima copia de seguridad
set -euo pipefail

config="${P5HRT_BOOT_CONFIG:-/boot/firmware/config.txt}"
backup_dir="${P5HRT_BOOT_BACKUP_DIR:-/boot/firmware}"
device="${P5HRT_HAILO_BDF:-0001:01:00.0}"
key="dtparam=pciex1_gen"

die() {
    echo "pcie-gen: $*" >&2
    exit 1
}

configured_generation() {
    grep -oP "^\s*${key}=\K[0-9]+" "${config}" | tail -1 || true
}

show_status() {
    local configured
    configured="$(configured_generation)"
    echo "config.txt      : ${config}"
    echo "  ${key} = ${configured:-(no declarado, el firmware usa su valor por defecto)}"
    echo "enlace negociado:"
    for field in current_link_speed max_link_speed current_link_width max_link_width; do
        local path="/sys/bus/pci/devices/${device}/${field}"
        if [[ -r "${path}" ]]; then
            printf "  %-20s %s\n" "${field}" "$(cat "${path}")"
        else
            printf "  %-20s (no disponible)\n" "${field}"
        fi
    done

    if [[ -n "${configured}" ]]; then
        local negotiated
        negotiated="$(cat "/sys/bus/pci/devices/${device}/current_link_speed" 2>/dev/null || echo "")"
        local expected=""
        case "${configured}" in
            1) expected="2.5 GT/s PCIe" ;;
            2) expected="5.0 GT/s PCIe" ;;
            3) expected="8.0 GT/s PCIe" ;;
        esac
        if [[ -n "${expected}" && -n "${negotiated}" && "${expected}" != "${negotiated}" ]]; then
            echo
            echo "AVISO: config.txt pide Gen ${configured} (${expected}) pero el enlace esta a"
            echo "       ${negotiated}. Falta reiniciar para que el cambio surta efecto."
        fi
    fi
}

set_generation() {
    local wanted="$1"
    local apply="$2"

    case "${wanted}" in
        1 | 2 | 3) ;;
        *) die "generacion invalida '${wanted}'; usa 1, 2 o 3" ;;
    esac
    [[ -r "${config}" ]] || die "no se puede leer ${config}"
    grep -qE "^\s*${key}=" "${config}" ||
        die "${config} no declara ${key}. Anadelo a mano bajo [all] antes de usar este guion."

    local current
    current="$(configured_generation)"
    if [[ "${current}" == "${wanted}" ]]; then
        echo "config.txt ya pide Gen ${wanted}; no hay nada que cambiar."
        return 0
    fi

    local proposed
    proposed="$(mktemp)"
    sed -E "s|^(\s*${key})=[0-9]+|\1=${wanted}|" "${config}" >"${proposed}"

    echo "Cambio propuesto en ${config}:"
    diff -u "${config}" "${proposed}" || true

    if [[ "${apply}" != "yes" ]]; then
        echo
        echo "No se ha escrito nada. Repite con --yes para aplicarlo."
        rm -f "${proposed}"
        return 0
    fi

    local stamp backup
    stamp="$(date +%Y%m%d-%H%M%S)"
    backup="${backup_dir}/config.txt.p5hrt-${stamp}"
    sudo cp -- "${config}" "${backup}"
    sudo cp -- "${proposed}" "${config}"
    sudo sync
    rm -f "${proposed}"

    echo
    echo "Aplicado. Copia de seguridad en ${backup}"
    echo "Reinicia para que el enlace se renegocie:  sudo reboot"
}

restore_backup() {
    local latest
    latest="$(ls -1t "${backup_dir}"/config.txt.p5hrt-* 2>/dev/null | head -1 || true)"
    [[ -n "${latest}" ]] || die "no hay ninguna copia de seguridad en ${backup_dir}"
    echo "Restaurando ${latest} sobre ${config}:"
    diff -u "${config}" "${latest}" || true
    sudo cp -- "${latest}" "${config}"
    sudo sync
    echo "Restaurado. Reinicia para que surta efecto."
}

command="${1:-status}"
case "${command}" in
    status)
        show_status
        ;;
    set)
        [[ $# -ge 2 ]] || die "uso: $0 set {1|2|3} [--yes]"
        set_generation "$2" "$([[ "${3:-}" == "--yes" ]] && echo yes || echo no)"
        ;;
    restore)
        restore_backup
        ;;
    *)
        die "orden desconocida '${command}'; usa status, set o restore"
        ;;
esac
