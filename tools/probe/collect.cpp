#include "report.hpp"

#include "p5hrt/sysread.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <sstream>

#ifndef P5HRT_VERSION
#define P5HRT_VERSION "desconocida"
#endif
#ifndef P5HRT_GIT_COMMIT
#define P5HRT_GIT_COMMIT "unknown"
#endif
#ifndef P5HRT_BUILD_TYPE
#define P5HRT_BUILD_TYPE "unknown"
#endif
#ifndef P5HRT_HAILORT_BUILD_VERSION
#define P5HRT_HAILORT_BUILD_VERSION "unknown"
#endif

namespace p5hrt::probe {

namespace {

// Umbrales del criterio de salida de la Etapa 0. Estan aqui, con nombre, para
// poder discutirlos: son decisiones de proyecto, no constantes magicas.
constexpr double kIdleTemperatureWarnCelsius = 70.0;
constexpr int64_t kMemlockWarnBytes = 64 * 1024 * 1024;
constexpr std::string_view kGen3LinkSpeed = "8.0 GT/s PCIe";

std::string utc_timestamp()
{
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
    ::gmtime_r(&seconds, &utc);
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buffer;
}

std::vector<PackageInfo> probe_packages()
{
    std::vector<PackageInfo> packages;
    // Solo paquetes instalados: dpkg-query lista tambien los desinstalados
    // con estado 'un', que no aportan nada al informe.
    auto output = sysread::command_output(
        "dpkg-query -W -f='${db:Status-Abbrev} ${Package} ${Version}\\n' "
        "'hailo*' 'rpicam-apps-hailo*' 2>/dev/null");
    if (!output) {
        return packages;
    }
    std::istringstream stream(*output);
    std::string line;
    while (std::getline(stream, line)) {
        std::istringstream fields(line);
        std::string status;
        PackageInfo package;
        if (!(fields >> status >> package.name >> package.version)) {
            continue;
        }
        if (status.rfind("ii", 0) != 0) {
            continue;
        }
        packages.push_back(std::move(package));
    }
    return packages;
}

std::vector<std::string> probe_boot_config()
{
    std::vector<std::string> entries;
    for (const char *path : {"/boot/firmware/config.txt", "/boot/config.txt"}) {
        for (const std::string &line : sysread::lines(path)) {
            const std::string_view trimmed = sysread::trim(line);
            if (trimmed.empty() || trimmed.front() == '#') {
                continue;
            }
            if (trimmed.find("pcie") != std::string_view::npos ||
                trimmed.find("arm_freq") != std::string_view::npos ||
                trimmed.find("over_voltage") != std::string_view::npos ||
                trimmed.find("force_turbo") != std::string_view::npos) {
                entries.emplace_back(trimmed);
            }
        }
        if (!entries.empty()) {
            break;
        }
    }
    return entries;
}

void add(std::vector<Finding> &findings, Severity severity, std::string code, std::string message)
{
    findings.push_back({severity, std::move(code), std::move(message)});
}

void evaluate_hailo(const Report &report, std::vector<Finding> &findings)
{
    if (report.hailo.devices.empty()) {
        add(findings, Severity::Error, "hailo.absent",
            "No se detecto ningun dispositivo Hailo. Sin acelerador no hay linea base.");
        return;
    }
    if (report.hailo.devices.size() > 1) {
        add(findings, Severity::Warn, "hailo.multiple",
            "Se detecto mas de un dispositivo Hailo; p5hrt asume un unico propietario.");
    }

    for (const HailoDeviceInfo &device : report.hailo.devices) {
        if (device.error) {
            add(findings, Severity::Error, "hailo.unreadable",
                device.device_id + ": " + *device.error +
                    ". Suele indicar que otro proceso ya tiene el dispositivo.");
            continue;
        }
        if (device.architecture) {
            const bool supported =
                *device.architecture == "HAILO8L" || *device.architecture == "HAILO8";
            if (!supported) {
                add(findings, Severity::Error, "hailo.arch",
                    "Arquitectura " + *device.architecture +
                        " fuera del alcance de p5hrt 1.0 (Hailo-8L primario, Hailo-8 secundario).");
            } else {
                add(findings, Severity::Ok, "hailo.arch",
                    "Arquitectura " + *device.architecture + " dentro del alcance del proyecto.");
            }
        }
        if (device.firmware && report.hailo.driver_version) {
            const std::string firmware = std::to_string(device.firmware->major) + "." +
                                         std::to_string(device.firmware->minor) + "." +
                                         std::to_string(device.firmware->revision);
            if (firmware != *report.hailo.driver_version) {
                add(findings, Severity::Warn, "hailo.version.skew",
                    "Firmware " + firmware + " y driver " + *report.hailo.driver_version +
                        " no coinciden.");
            }
        }
        if (device.firmware && !device.firmware->is_release) {
            add(findings, Severity::Warn, "hailo.firmware.develop",
                "El firmware no es una compilacion de release; los tiempos no son comparables.");
        }
    }

    if (report.hailo.driver_version && *report.hailo.driver_version != report.hailo.library_version) {
        add(findings, Severity::Warn, "hailo.driver.skew",
            "libhailort " + report.hailo.library_version + " y driver " +
                *report.hailo.driver_version + " no coinciden.");
    }
}

void evaluate_pcie(const Report &report, std::vector<Finding> &findings)
{
    if (report.pcie.empty()) {
        add(findings, Severity::Error, "pcie.absent",
            "El dispositivo Hailo no aparece en el bus PCIe.");
        return;
    }
    for (const PcieDeviceInfo &device : report.pcie) {
        if (device.current_link_speed && *device.current_link_speed == kGen3LinkSpeed) {
            add(findings, Severity::Ok, "pcie.gen3",
                device.bdf + " enlazado a Gen 3 (" + *device.current_link_speed + ").");
        } else {
            add(findings, Severity::Warn, "pcie.gen2",
                device.bdf + " no esta a Gen 3 (" +
                    device.current_link_speed.value_or("velocidad desconocida") +
                    "). En el AI Kit original hay que declarar dtparam=pciex1_gen=3.");
        }
        if (device.speed_downgraded()) {
            add(findings, Severity::Warn, "pcie.downgraded",
                device.bdf + " negocio menos velocidad de la que soporta.");
        }
    }
}

void evaluate_host(const Report &report, std::vector<Finding> &findings)
{
    if (report.host.throttle.any_now()) {
        add(findings, Severity::Error, "thermal.throttled.now",
            "La Pi esta limitada en este momento. Cualquier medicion tomada ahora es ruido.");
    } else if (report.host.throttle.any_since_boot()) {
        add(findings, Severity::Warn, "thermal.throttled.boot",
            "Hubo limitacion desde el arranque. Revisa alimentacion y refrigeracion antes de "
            "congelar la linea base.");
    } else if (report.host.throttle.raw) {
        add(findings, Severity::Ok, "thermal.clean",
            "Sin limitacion registrada desde el arranque.");
    } else {
        add(findings, Severity::Warn, "thermal.unknown",
            "No se pudo leer vcgencmd get_throttled; el estado de limitacion es desconocido.");
    }

    for (const ThermalZone &zone : report.host.thermal) {
        if (zone.celsius > kIdleTemperatureWarnCelsius) {
            add(findings, Severity::Warn, "thermal.hot",
                "Zona " + zone.type + " a " + std::to_string(static_cast<int>(zone.celsius)) +
                    " C. Deja enfriar antes de medir.");
        }
    }

    std::string governors;
    bool all_performance = !report.host.cpu.cores.empty();
    for (const CpuCoreInfo &core : report.host.cpu.cores) {
        const std::string governor = core.governor.value_or("desconocido");
        all_performance = all_performance && governor == "performance";
        if (governors.find(governor) == std::string::npos) {
            governors += (governors.empty() ? "" : ", ") + governor;
        }
    }
    if (!all_performance) {
        add(findings, Severity::Warn, "cpu.governor",
            "Governor " + governors +
                ". MVP 0 debe comparar explicitamente contra performance; hasta entonces la "
                "frecuencia varia entre ejecuciones.");
    }

    // El Pi 5 arranca por defecto kernel_2712.img, con paginas de 16 kB. Ver
    // 4 kB significa que config.txt fuerza el kernel generico kernel8.img, lo
    // que cambia la cobertura del TLB sobre los tensores. Es una diferencia
    // real respecto de la configuracion de fabrica y una linea base tomada asi
    // no es comparable con una tomada en otra Pi.
    constexpr int64_t kPi5DefaultPageSize = 16384;
    const bool is_pi5 = report.host.cpu.board_model &&
                        report.host.cpu.board_model->find("Raspberry Pi 5") != std::string::npos;
    if (is_pi5 && report.host.memory.page_size_bytes > 0 &&
        report.host.memory.page_size_bytes != kPi5DefaultPageSize) {
        add(findings, Severity::Warn, "kernel.page_size",
            "Paginas de " + std::to_string(report.host.memory.page_size_bytes / 1024) +
                " kB con kernel " + report.host.os.kernel_release +
                ". El Pi 5 usa 16 kB por defecto (kernel_2712.img); esto indica un "
                "kernel=kernel8.img en config.txt. Afecta al TLB y hace que esta linea base "
                "no sea comparable con la de una Pi sin ese ajuste.");
    }

    if (report.host.memory.swap_total_kb && *report.host.memory.swap_total_kb > 0) {
        add(findings, Severity::Warn, "memory.swap",
            "Hay swap activa. Una sola pagina intercambiada arruina la latencia p99.");
    }
    if (report.host.memory.memlock_limit_bytes && *report.host.memory.memlock_limit_bytes >= 0 &&
        *report.host.memory.memlock_limit_bytes < kMemlockWarnBytes) {
        add(findings, Severity::Warn, "memory.memlock",
            "RLIMIT_MEMLOCK es de " +
                std::to_string(*report.host.memory.memlock_limit_bytes / 1024) +
                " kB. El daemon de MVP 1 necesita fijar sus buffers.");
    }
}

void evaluate_hefs(const Report &report, std::vector<Finding> &findings)
{
    if (report.hefs.empty()) {
        add(findings, Severity::Warn, "hef.none",
            "No se encontro ningun HEF. MVP 0 necesita al menos un modelo pequeno, uno mediano y "
            "uno pesado.");
        return;
    }
    const size_t failed = static_cast<size_t>(
        std::count_if(report.hefs.begin(), report.hefs.end(),
                      [](const HefInfo &hef) { return hef.error.has_value(); }));
    if (failed > 0) {
        add(findings, Severity::Warn, "hef.unreadable",
            std::to_string(failed) + " HEF no pudieron leerse.");
    }
    add(findings, Severity::Ok, "hef.found",
        std::to_string(report.hefs.size() - failed) + " HEF legibles encontrados.");
}

} // namespace

bool Report::has_errors() const
{
    return std::any_of(findings.begin(), findings.end(),
                       [](const Finding &finding) { return finding.severity == Severity::Error; });
}

Report collect(const Options &options)
{
    Report report;
    report.generated_at_utc = utc_timestamp();
    report.build.version = P5HRT_VERSION;
    report.build.git_commit = P5HRT_GIT_COMMIT;
    report.build.build_type = P5HRT_BUILD_TYPE;
    report.build.compiler = __VERSION__;
    report.build.hailort_build_version = P5HRT_HAILORT_BUILD_VERSION;

    report.host = probe_host();
    report.pcie = probe_pcie(P5HRT_HAILO_PCI_VENDOR_ID);
    report.hailo = probe_hailo(options.open_devices);
    report.hefs = scan_hefs(options.hef_roots.empty() ? default_hef_search_paths()
                                                      : options.hef_roots,
                            options.inspect_hefs);
    report.packages = probe_packages();
    report.boot_config_pcie = probe_boot_config();

    evaluate_hailo(report, report.findings);
    evaluate_pcie(report, report.findings);
    evaluate_host(report, report.findings);
    evaluate_hefs(report, report.findings);

    // Los problemas primero: el informe se lee de arriba abajo.
    std::stable_sort(report.findings.begin(), report.findings.end(),
                     [](const Finding &a, const Finding &b) { return a.severity > b.severity; });
    return report;
}

} // namespace p5hrt::probe
