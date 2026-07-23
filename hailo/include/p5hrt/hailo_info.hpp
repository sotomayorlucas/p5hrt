#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// Identificador de fabricante PCIe de Hailo Technologies Ltd.
#define P5HRT_HAILO_PCI_VENDOR_ID 0x1e60

namespace p5hrt {

struct FirmwareVersion {
    uint32_t major = 0;
    uint32_t minor = 0;
    uint32_t revision = 0;
    bool is_release = false;
    bool extended_context_switch_buffer = false;

    std::string to_string() const;
};

struct HailoDeviceInfo {
    std::string device_id;
    // Si el dispositivo existe pero no pudo abrirse (ocupado por otro proceso,
    // permisos, firmware caido) se informa el motivo en lugar de omitirlo.
    std::optional<std::string> error;

    std::optional<std::string> board_name;
    std::optional<std::string> architecture;
    std::optional<std::string> serial_number;
    std::optional<std::string> part_number;
    std::optional<std::string> product_name;
    std::optional<uint32_t> protocol_version;
    std::optional<uint32_t> logger_version;
    std::optional<FirmwareVersion> firmware;

    std::optional<uint32_t> nnc_clock_rate_hz;
    std::optional<std::string> boot_source;
    std::optional<uint32_t> lcs;
    std::optional<std::string> soc_id;

    std::optional<double> ts0_celsius;
    std::optional<double> ts1_celsius;
    std::optional<double> on_die_voltage;
};

struct HailoStackInfo {
    std::string library_version;
    std::optional<std::string> driver_version;
    std::vector<std::string> device_nodes;
    std::vector<std::string> scanned_ids;
    std::optional<std::string> scan_error;
    std::vector<HailoDeviceInfo> devices;
};

// `open_devices` controla si se abre cada dispositivo para interrogar al
// firmware. Con false solo se enumera, lo que evita competir con un p5hrtd
// en ejecucion.
HailoStackInfo probe_hailo(bool open_devices);

struct HefStreamInfo {
    std::string name;
    std::string network_name;
    std::string format_type;
    std::string format_order;
    bool is_nms = false;
    std::optional<uint32_t> height;
    std::optional<uint32_t> width;
    std::optional<uint32_t> features;
    uint32_t frame_size_bytes = 0;
    float qp_zp = 0.0F;
    float qp_scale = 0.0F;
};

struct HefInfo {
    std::string path;
    uintmax_t size_bytes = 0;
    std::optional<std::string> error;
    std::vector<std::string> network_groups;
    bool multi_context = false;
    std::vector<HefStreamInfo> inputs;
    std::vector<HefStreamInfo> outputs;
};

// Directorios donde buscar HEF cuando no se indica ninguno.
std::vector<std::filesystem::path> default_hef_search_paths();

// `deep` decide si se abre cada HEF para extraer formas y cuantizacion.
std::vector<HefInfo> scan_hefs(const std::vector<std::filesystem::path> &roots, bool deep);

} // namespace p5hrt
