#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace p5hrt {

struct OsInfo {
    std::optional<std::string> pretty_name;
    std::optional<std::string> version_id;
    std::optional<std::string> hostname;
    std::string kernel_release;
    std::string kernel_version;
    std::string machine;
};

struct CpuCoreInfo {
    unsigned id = 0;
    std::optional<std::string> governor;
    std::optional<int64_t> cur_khz;
    std::optional<int64_t> min_khz;
    std::optional<int64_t> max_khz;
};

struct CpuInfo {
    std::optional<std::string> board_model; // /proc/device-tree/model
    std::optional<std::string> soc;         // p.ej. brcm,bcm2712
    std::optional<std::string> part;        // p.ej. Cortex-A76
    std::optional<std::string> features;    // linea Features de /proc/cpuinfo
    unsigned online_cores = 0;
    std::vector<CpuCoreInfo> cores;
};

struct MemoryInfo {
    std::optional<int64_t> total_kb;
    std::optional<int64_t> available_kb;
    std::optional<int64_t> free_kb;
    std::optional<int64_t> swap_total_kb;
    std::optional<int64_t> hugepages_total;
    std::optional<int64_t> hugepages_free;
    std::optional<int64_t> hugepage_size_kb;
    // Limite de memoria bloqueable: relevante porque el runtime reserva y
    // fija los buffers durante el arranque.
    std::optional<int64_t> memlock_limit_bytes;
    // Tamano de pagina. No es un detalle: decide la cobertura del TLB sobre
    // los tensores y que kernel esta arrancado. El Pi 5 usa 16 kB con su
    // kernel propio (kernel_2712.img) y 4 kB con el generico (kernel8.img).
    int64_t page_size_bytes = 0;
};

struct ThermalZone {
    std::string type;
    double celsius = 0.0;
};

// Bits de vcgencmd get_throttled. Sin vcgencmd disponible, `raw` queda vacio
// y todas las banderas se quedan en false.
struct ThrottleInfo {
    std::optional<uint32_t> raw;
    bool undervoltage_now = false;
    bool freq_capped_now = false;
    bool throttled_now = false;
    bool soft_temp_limit_now = false;
    bool undervoltage_since_boot = false;
    bool freq_capped_since_boot = false;
    bool throttled_since_boot = false;
    bool soft_temp_limit_since_boot = false;

    bool any_now() const;
    bool any_since_boot() const;
};

struct PcieDeviceInfo {
    std::string bdf;
    std::optional<std::string> vendor_id;
    std::optional<std::string> device_id;
    std::optional<std::string> driver;
    std::optional<std::string> current_link_speed;
    std::optional<std::string> max_link_speed;
    std::optional<int64_t> current_link_width;
    std::optional<int64_t> max_link_width;

    // El Pi 5 expone un unico carril, asi que un ancho menor que el maximo
    // del dispositivo es normal; una velocidad menor que la maxima no lo es.
    bool speed_downgraded() const;
};

struct HostInfo {
    OsInfo os;
    CpuInfo cpu;
    MemoryInfo memory;
    std::vector<ThermalZone> thermal;
    ThrottleInfo throttle;
    std::optional<double> load1;
    std::optional<double> load5;
    std::optional<double> load15;
    std::optional<int64_t> uptime_seconds;
};

HostInfo probe_host();

// Dispositivos PCIe de un fabricante concreto (0x1e60 = Hailo Technologies).
std::vector<PcieDeviceInfo> probe_pcie(uint16_t vendor_id);

} // namespace p5hrt
