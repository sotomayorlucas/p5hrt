#include "p5hrt/hostinfo.hpp"

#include "p5hrt/sysread.hpp"

#include <sys/resource.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <sstream>

namespace p5hrt {

namespace {

namespace fs = std::filesystem;

// Identificadores CPU part de ARM presentes en las Raspberry Pi recientes.
std::optional<std::string> cpu_part_name(std::string_view part_id)
{
    if (part_id == "0xd0b") {
        return "Cortex-A76";
    }
    if (part_id == "0xd08") {
        return "Cortex-A72";
    }
    if (part_id == "0xd03") {
        return "Cortex-A53";
    }
    return std::nullopt;
}

std::optional<std::string> proc_cpuinfo_field(std::string_view key)
{
    for (const std::string &line : sysread::lines("/proc/cpuinfo")) {
        const size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        if (sysread::trim(std::string_view(line).substr(0, colon)) == key) {
            return std::string(sysread::trim(std::string_view(line).substr(colon + 1)));
        }
    }
    return std::nullopt;
}

OsInfo probe_os()
{
    OsInfo os;
    os.pretty_name = sysread::key_value("/etc/os-release", "PRETTY_NAME", '=');
    os.version_id = sysread::key_value("/etc/os-release", "VERSION_ID", '=');
    os.hostname = sysread::text("/proc/sys/kernel/hostname");

    utsname uts{};
    if (::uname(&uts) == 0) {
        os.kernel_release = uts.release;
        os.kernel_version = uts.version;
        os.machine = uts.machine;
    }
    return os;
}

CpuInfo probe_cpu()
{
    CpuInfo cpu;
    cpu.board_model = sysread::device_tree_string("/proc/device-tree/model");
    cpu.soc = sysread::device_tree_string("/proc/device-tree/compatible");
    cpu.features = proc_cpuinfo_field("Features");

    if (auto part = proc_cpuinfo_field("CPU part")) {
        cpu.part = cpu_part_name(*part).value_or(*part);
    }

    const long online = ::sysconf(_SC_NPROCESSORS_ONLN);
    cpu.online_cores = online > 0 ? static_cast<unsigned>(online) : 0;

    for (unsigned id = 0; id < cpu.online_cores; ++id) {
        const fs::path base = fs::path("/sys/devices/system/cpu") / ("cpu" + std::to_string(id)) / "cpufreq";
        CpuCoreInfo core;
        core.id = id;
        core.governor = sysread::text(base / "scaling_governor");
        core.cur_khz = sysread::integer(base / "scaling_cur_freq");
        core.min_khz = sysread::integer(base / "cpuinfo_min_freq");
        core.max_khz = sysread::integer(base / "cpuinfo_max_freq");
        cpu.cores.push_back(std::move(core));
    }
    return cpu;
}

// Los valores de /proc/meminfo llegan como "MemTotal:  16000000 kB".
std::optional<int64_t> meminfo_kb(std::string_view key)
{
    auto raw = sysread::key_value("/proc/meminfo", key, ':');
    if (!raw) {
        return std::nullopt;
    }
    const std::string_view value = sysread::trim(*raw);
    int64_t number = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
    if (result.ec != std::errc{}) {
        return std::nullopt;
    }
    return number;
}

MemoryInfo probe_memory()
{
    MemoryInfo memory;
    memory.total_kb = meminfo_kb("MemTotal");
    memory.available_kb = meminfo_kb("MemAvailable");
    memory.free_kb = meminfo_kb("MemFree");
    memory.swap_total_kb = meminfo_kb("SwapTotal");
    memory.hugepages_total = meminfo_kb("HugePages_Total");
    memory.hugepages_free = meminfo_kb("HugePages_Free");
    memory.hugepage_size_kb = meminfo_kb("Hugepagesize");

    memory.page_size_bytes = static_cast<int64_t>(::sysconf(_SC_PAGESIZE));

    rlimit limit{};
    if (::getrlimit(RLIMIT_MEMLOCK, &limit) == 0) {
        memory.memlock_limit_bytes = limit.rlim_cur == RLIM_INFINITY
                                         ? -1
                                         : static_cast<int64_t>(limit.rlim_cur);
    }
    return memory;
}

std::vector<ThermalZone> probe_thermal()
{
    std::vector<ThermalZone> zones;
    std::error_code error;
    fs::directory_iterator iterator("/sys/class/thermal", error);
    if (error) {
        return zones;
    }
    for (const fs::directory_entry &entry : iterator) {
        if (entry.path().filename().string().rfind("thermal_zone", 0) != 0) {
            continue;
        }
        auto millidegrees = sysread::integer(entry.path() / "temp");
        if (!millidegrees) {
            continue;
        }
        ThermalZone zone;
        zone.type = sysread::text(entry.path() / "type").value_or(entry.path().filename().string());
        zone.celsius = static_cast<double>(*millidegrees) / 1000.0;
        zones.push_back(std::move(zone));
    }
    std::sort(zones.begin(), zones.end(),
              [](const ThermalZone &a, const ThermalZone &b) { return a.type < b.type; });
    return zones;
}

ThrottleInfo probe_throttle()
{
    ThrottleInfo throttle;
    // El firmware del Pi solo expone estos bits por el buzon; vcgencmd es la
    // via soportada. Es una lectura de diagnostico, fuera del camino critico.
    auto output = sysread::command_output("vcgencmd get_throttled");
    if (!output) {
        return throttle;
    }
    const size_t marker = output->find("0x");
    if (marker == std::string::npos) {
        return throttle;
    }
    unsigned long bits = 0;
    try {
        bits = std::stoul(output->substr(marker), nullptr, 16);
    } catch (const std::exception &) {
        return throttle;
    }

    throttle.raw = static_cast<uint32_t>(bits);
    throttle.undervoltage_now = (bits & (1UL << 0)) != 0;
    throttle.freq_capped_now = (bits & (1UL << 1)) != 0;
    throttle.throttled_now = (bits & (1UL << 2)) != 0;
    throttle.soft_temp_limit_now = (bits & (1UL << 3)) != 0;
    throttle.undervoltage_since_boot = (bits & (1UL << 16)) != 0;
    throttle.freq_capped_since_boot = (bits & (1UL << 17)) != 0;
    throttle.throttled_since_boot = (bits & (1UL << 18)) != 0;
    throttle.soft_temp_limit_since_boot = (bits & (1UL << 19)) != 0;
    return throttle;
}

} // namespace

bool ThrottleInfo::any_now() const
{
    return undervoltage_now || freq_capped_now || throttled_now || soft_temp_limit_now;
}

bool ThrottleInfo::any_since_boot() const
{
    return undervoltage_since_boot || freq_capped_since_boot || throttled_since_boot ||
           soft_temp_limit_since_boot;
}

bool PcieDeviceInfo::speed_downgraded() const
{
    return current_link_speed && max_link_speed && *current_link_speed != *max_link_speed;
}

HostInfo probe_host()
{
    HostInfo host;
    host.os = probe_os();
    host.cpu = probe_cpu();
    host.memory = probe_memory();
    host.thermal = probe_thermal();
    host.throttle = probe_throttle();

    if (auto loadavg = sysread::text("/proc/loadavg")) {
        std::istringstream stream(*loadavg);
        double one = 0.0;
        double five = 0.0;
        double fifteen = 0.0;
        if (stream >> one >> five >> fifteen) {
            host.load1 = one;
            host.load5 = five;
            host.load15 = fifteen;
        }
    }
    if (auto uptime = sysread::text("/proc/uptime")) {
        std::istringstream stream(*uptime);
        double seconds = 0.0;
        if (stream >> seconds) {
            host.uptime_seconds = static_cast<int64_t>(seconds);
        }
    }
    return host;
}

std::vector<PcieDeviceInfo> probe_pcie(uint16_t vendor_id)
{
    std::vector<PcieDeviceInfo> devices;
    char wanted[8];
    std::snprintf(wanted, sizeof(wanted), "0x%04x", vendor_id);

    std::error_code error;
    fs::directory_iterator iterator("/sys/bus/pci/devices", error);
    if (error) {
        return devices;
    }
    for (const fs::directory_entry &entry : iterator) {
        auto vendor = sysread::text(entry.path() / "vendor");
        if (!vendor || *vendor != wanted) {
            continue;
        }
        PcieDeviceInfo device;
        device.bdf = entry.path().filename().string();
        device.vendor_id = vendor;
        device.device_id = sysread::text(entry.path() / "device");
        device.current_link_speed = sysread::text(entry.path() / "current_link_speed");
        device.max_link_speed = sysread::text(entry.path() / "max_link_speed");
        device.current_link_width = sysread::integer(entry.path() / "current_link_width");
        device.max_link_width = sysread::integer(entry.path() / "max_link_width");

        std::error_code link_error;
        const fs::path driver_link = entry.path() / "driver";
        if (fs::exists(driver_link, link_error)) {
            const fs::path target = fs::read_symlink(driver_link, link_error);
            if (!link_error) {
                device.driver = target.filename().string();
            }
        }
        devices.push_back(std::move(device));
    }
    std::sort(devices.begin(), devices.end(),
              [](const PcieDeviceInfo &a, const PcieDeviceInfo &b) { return a.bdf < b.bdf; });
    return devices;
}

} // namespace p5hrt
