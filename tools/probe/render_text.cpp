#include "report.hpp"

#include <algorithm>
#include <cstdio>
#include <ostream>
#include <string>

namespace p5hrt::probe {

namespace {

constexpr size_t kLabelWidth = 24;

void heading(std::ostream &out, std::string_view title)
{
    out << "\n" << title << "\n";
    out << std::string(title.size(), '-') << "\n";
}

void field(std::ostream &out, std::string_view label, std::string_view value)
{
    // Una etiqueta mas larga que la columna desplaza el valor en lugar de
    // recortarse: perder un nombre de paquete seria peor que perder la
    // alineacion de una linea.
    out << "  " << label;
    const size_t padding = label.size() < kLabelWidth ? kLabelWidth - label.size() : 0;
    out << std::string(padding, ' ') << ' ' << value << "\n";
}

// std::string y const char[] convierten igual de bien a string_view que a
// optional<string>, asi que sin estas sobrecargas exactas cada llamada con un
// literal o un std::string seria ambigua.
void field(std::ostream &out, std::string_view label, const std::string &value)
{
    field(out, label, std::string_view(value));
}

void field(std::ostream &out, std::string_view label, const char *value)
{
    field(out, label, std::string_view(value));
}

void field(std::ostream &out, std::string_view label, const std::optional<std::string> &value)
{
    field(out, label, value.value_or("(no disponible)"));
}

std::string mhz(const std::optional<int64_t> &khz)
{
    if (!khz) {
        return "?";
    }
    return std::to_string(*khz / 1000) + " MHz";
}

std::string gib(const std::optional<int64_t> &kb)
{
    if (!kb) {
        return "(no disponible)";
    }
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%.2f GiB (%lld kB)",
                  static_cast<double>(*kb) / (1024.0 * 1024.0), static_cast<long long>(*kb));
    return buffer;
}

std::string celsius(double value)
{
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%.1f C", value);
    return buffer;
}

const char *severity_tag(Severity severity)
{
    switch (severity) {
    case Severity::Error:
        return "[ERROR]";
    case Severity::Warn:
        return "[AVISO]";
    case Severity::Ok:
    default:
        return "[  ok ]";
    }
}

std::string stream_shape(const HefStreamInfo &stream)
{
    if (stream.is_nms) {
        return "NMS";
    }
    if (!stream.height || !stream.width || !stream.features) {
        return "?";
    }
    return std::to_string(*stream.height) + "x" + std::to_string(*stream.width) + "x" +
           std::to_string(*stream.features);
}

void render_hailo(const Report &report, std::ostream &out)
{
    heading(out, "HAILO");
    field(out, "libhailort", report.hailo.library_version);
    field(out, "driver hailo_pci", report.hailo.driver_version);

    std::string nodes;
    for (const std::string &node : report.hailo.device_nodes) {
        nodes += (nodes.empty() ? "" : " ") + node;
    }
    field(out, "nodos", nodes.empty() ? "(ninguno)" : nodes);

    if (report.hailo.scan_error) {
        field(out, "scan", *report.hailo.scan_error);
    }

    for (const HailoDeviceInfo &device : report.hailo.devices) {
        out << "\n  Dispositivo " << device.device_id << "\n";
        if (device.error) {
            field(out, "  estado", *device.error);
            continue;
        }
        field(out, "  arquitectura", device.architecture);
        field(out, "  board name", device.board_name);
        field(out, "  producto", device.product_name);
        field(out, "  part number", device.part_number);
        field(out, "  numero de serie", device.serial_number);
        if (device.firmware) {
            field(out, "  firmware", device.firmware->to_string());
        }
        if (device.protocol_version) {
            field(out, "  protocolo", std::to_string(*device.protocol_version));
        }
        if (device.nnc_clock_rate_hz) {
            field(out, "  reloj NNC",
                  std::to_string(*device.nnc_clock_rate_hz / 1000000) + " MHz");
        }
        field(out, "  boot source", device.boot_source);
        if (device.lcs) {
            field(out, "  lcs", std::to_string(*device.lcs));
        }
        field(out, "  soc id", device.soc_id);
        if (device.ts0_celsius && device.ts1_celsius) {
            field(out, "  temperatura",
                  "ts0 " + celsius(*device.ts0_celsius) + " / ts1 " + celsius(*device.ts1_celsius));
        }
        if (device.on_die_voltage) {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%.3f V", *device.on_die_voltage);
            field(out, "  tension on-die", buffer);
        }
    }
}

} // namespace

void render_text(const Report &report, std::ostream &out)
{
    out << "p5hrt-probe " << report.build.version << " (" << report.build.git_commit << ")  "
        << report.generated_at_utc << "\n";

    heading(out, "PLATAFORMA");
    field(out, "placa", report.host.cpu.board_model);
    field(out, "sistema", report.host.os.pretty_name);
    field(out, "kernel", report.host.os.kernel_release + " " + report.host.os.machine);
    field(out, "hostname", report.host.os.hostname);
    if (report.host.uptime_seconds) {
        const int64_t seconds = *report.host.uptime_seconds;
        field(out, "uptime", std::to_string(seconds / 3600) + " h " +
                                 std::to_string((seconds % 3600) / 60) + " min");
    }

    heading(out, "CPU");
    field(out, "nucleo", report.host.cpu.part);
    field(out, "soc", report.host.cpu.soc);
    field(out, "nucleos en linea", std::to_string(report.host.cpu.online_cores));
    field(out, "features", report.host.cpu.features);
    for (const CpuCoreInfo &core : report.host.cpu.cores) {
        field(out, "  cpu" + std::to_string(core.id),
              core.governor.value_or("?") + "  " + mhz(core.cur_khz) + "  (" + mhz(core.min_khz) +
                  " .. " + mhz(core.max_khz) + ")");
    }
    if (report.host.load1) {
        char buffer[48];
        std::snprintf(buffer, sizeof(buffer), "%.2f %.2f %.2f", *report.host.load1,
                      *report.host.load5, *report.host.load15);
        field(out, "carga", buffer);
    }

    heading(out, "MEMORIA");
    field(out, "tamano de pagina", std::to_string(report.host.memory.page_size_bytes / 1024) + " kB");
    field(out, "total", gib(report.host.memory.total_kb));
    field(out, "disponible", gib(report.host.memory.available_kb));
    field(out, "swap", gib(report.host.memory.swap_total_kb));
    if (report.host.memory.hugepages_total) {
        field(out, "huge pages",
              std::to_string(*report.host.memory.hugepages_total) + " de " +
                  std::to_string(report.host.memory.hugepage_size_kb.value_or(0)) + " kB");
    }
    if (report.host.memory.memlock_limit_bytes) {
        const int64_t limit = *report.host.memory.memlock_limit_bytes;
        field(out, "RLIMIT_MEMLOCK",
              limit < 0 ? "ilimitado" : std::to_string(limit / 1024) + " kB");
    }

    heading(out, "TERMICA");
    for (const ThermalZone &zone : report.host.thermal) {
        field(out, zone.type, celsius(zone.celsius));
    }
    if (report.host.throttle.raw) {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "0x%x", *report.host.throttle.raw);
        field(out, "get_throttled", buffer);
        field(out, "  ahora",
              report.host.throttle.any_now() ? "SI (limitado)" : "no");
        field(out, "  desde el arranque",
              report.host.throttle.any_since_boot() ? "SI" : "no");
    } else {
        field(out, "get_throttled", "(vcgencmd no disponible)");
    }

    heading(out, "PCIe");
    for (const PcieDeviceInfo &device : report.pcie) {
        field(out, device.bdf,
              device.vendor_id.value_or("?") + ":" + device.device_id.value_or("?") + "  driver " +
                  device.driver.value_or("(ninguno)"));
        field(out, "  velocidad",
              device.current_link_speed.value_or("?") + "  (max " +
                  device.max_link_speed.value_or("?") + ")");
        field(out, "  ancho",
              std::to_string(device.current_link_width.value_or(0)) + "x  (max " +
                  std::to_string(device.max_link_width.value_or(0)) + "x)");
    }
    for (const std::string &entry : report.boot_config_pcie) {
        field(out, "config.txt", entry);
    }

    render_hailo(report, out);

    heading(out, "MODELOS HEF");
    if (report.hefs.empty()) {
        out << "  (ninguno encontrado)\n";
    }
    for (const HefInfo &hef : report.hefs) {
        char size[24];
        std::snprintf(size, sizeof(size), "%6.1f MiB",
                      static_cast<double>(hef.size_bytes) / (1024.0 * 1024.0));
        out << "  " << size << "  " << hef.path << "\n";
        if (hef.error) {
            out << "              " << *hef.error << "\n";
            continue;
        }
        for (const HefStreamInfo &stream : hef.inputs) {
            out << "              in   " << stream_shape(stream) << " " << stream.format_type << " "
                << stream.format_order << "  " << stream.frame_size_bytes << " B  " << stream.name
                << "\n";
        }
        for (const HefStreamInfo &stream : hef.outputs) {
            out << "              out  " << stream_shape(stream) << " " << stream.format_type << " "
                << stream.format_order << "  " << stream.frame_size_bytes << " B  " << stream.name
                << "\n";
        }
    }

    heading(out, "PAQUETES");
    for (const PackageInfo &package : report.packages) {
        field(out, package.name, package.version);
    }
    field(out, "compilador", report.build.compiler);
    field(out, "build type", report.build.build_type);
    field(out, "HailoRT (build)", report.build.hailort_build_version);

    heading(out, "CRITERIO DE SALIDA - ETAPA 0");
    for (const Finding &finding : report.findings) {
        out << "  " << severity_tag(finding.severity) << " " << finding.code << ": "
            << finding.message << "\n";
    }

    const auto errors = std::count_if(
        report.findings.begin(), report.findings.end(),
        [](const Finding &finding) { return finding.severity == Severity::Error; });
    const auto warnings = std::count_if(
        report.findings.begin(), report.findings.end(),
        [](const Finding &finding) { return finding.severity == Severity::Warn; });
    out << "\n  " << errors << " error(es), " << warnings << " aviso(s).\n";
}

} // namespace p5hrt::probe
