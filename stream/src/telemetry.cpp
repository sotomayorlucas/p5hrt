#include "p5hrt/stream/telemetry.hpp"

#include "p5hrt/sysread.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <sstream>

namespace p5hrt::stream {

namespace {

namespace fs = std::filesystem;

constexpr uint64_t kSectorBytes = 512; // convención de /proc/diskstats

// Rate de un contador acumulativo entre dos snapshots. Los contadores solo
// crecen; si por un reinicio o vuelta del contador el actual fuera menor, se
// devuelve cero en vez de un valor absurdo.
float rate(uint64_t before, uint64_t after, double dt_seconds)
{
    if (dt_seconds <= 0.0 || after < before) {
        return 0.0F;
    }
    return static_cast<float>(static_cast<double>(after - before) / dt_seconds);
}

std::vector<std::string> split_fields(const std::string &line)
{
    std::vector<std::string> fields;
    std::istringstream stream(line);
    std::string field;
    while (stream >> field) {
        fields.push_back(field);
    }
    return fields;
}

uint64_t to_u64(const std::string &text)
{
    uint64_t value = 0;
    std::from_chars(text.data(), text.data() + text.size(), value);
    return value;
}

void read_cpu(TelemetrySnapshot &out)
{
    for (const std::string &line : sysread::lines("/proc/stat")) {
        if (line.rfind("cpu ", 0) == 0) {
            const std::vector<std::string> f = split_fields(line);
            // f[0]=="cpu", luego user nice system idle iowait irq softirq steal
            if (f.size() >= 9) {
                out.cpu_user = to_u64(f[1]);
                out.cpu_nice = to_u64(f[2]);
                out.cpu_system = to_u64(f[3]);
                out.cpu_idle = to_u64(f[4]);
                out.cpu_iowait = to_u64(f[5]);
                out.cpu_irq = to_u64(f[6]);
                out.cpu_softirq = to_u64(f[7]);
                out.cpu_steal = to_u64(f[8]);
            }
        } else if (line.rfind("ctxt ", 0) == 0) {
            out.ctxt = to_u64(split_fields(line).at(1));
        } else if (line.rfind("processes ", 0) == 0) {
            out.forks = to_u64(split_fields(line).at(1));
        } else if (line.rfind("procs_running ", 0) == 0) {
            out.procs_running = static_cast<uint32_t>(to_u64(split_fields(line).at(1)));
        }
    }
}

void read_disk(const std::string &device, TelemetrySnapshot &out)
{
    for (const std::string &line : sysread::lines("/proc/diskstats")) {
        const std::vector<std::string> f = split_fields(line);
        // Campos: major minor nombre rd_ios rd_merges rd_sectors rd_ticks
        //         wr_ios wr_merges wr_sectors ...
        if (f.size() >= 10 && f[2] == device) {
            out.disk_read_sectors = to_u64(f[5]);
            out.disk_write_sectors = to_u64(f[9]);
            return;
        }
    }
}

void read_net(const std::string &iface, TelemetrySnapshot &out)
{
    for (const std::string &line : sysread::lines("/proc/net/dev")) {
        const size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        const std::string_view name = sysread::trim(std::string_view(line).substr(0, colon));
        if (name != iface) {
            continue;
        }
        const std::vector<std::string> f = split_fields(line.substr(colon + 1));
        // rx: bytes packets errs drop fifo frame compressed multicast; tx a partir de f[8]
        if (f.size() >= 9) {
            out.net_rx_bytes = to_u64(f[0]);
            out.net_tx_bytes = to_u64(f[8]);
        }
        return;
    }
}

void read_mem(TelemetrySnapshot &out)
{
    if (auto total = sysread::key_value("/proc/meminfo", "MemTotal", ':')) {
        out.mem_total_kb = to_u64(std::string(sysread::trim(*total)));
    }
    if (auto avail = sysread::key_value("/proc/meminfo", "MemAvailable", ':')) {
        out.mem_available_kb = to_u64(std::string(sysread::trim(*avail)));
    }
}

void read_load(TelemetrySnapshot &out)
{
    if (auto text = sysread::text("/proc/loadavg")) {
        std::istringstream stream(*text);
        stream >> out.load1;
    }
}

uint32_t count_processes()
{
    uint32_t count = 0;
    std::error_code error;
    fs::directory_iterator iterator("/proc", error);
    if (error) {
        return 0;
    }
    for (const fs::directory_entry &entry : iterator) {
        const std::string name = entry.path().filename().string();
        if (!name.empty() && std::all_of(name.begin(), name.end(),
                                         [](char c) { return c >= '0' && c <= '9'; })) {
            ++count;
        }
    }
    return count;
}

uint32_t count_lines_minus_header(const char *path)
{
    const std::vector<std::string> lines = sysread::lines(path);
    return lines.size() > 1 ? static_cast<uint32_t>(lines.size() - 1) : 0;
}

double read_thermal()
{
    // La zona cpu-thermal es thermal_zone0 en el Pi 5; se lee directa por ser
    // el camino barato, sin recorrer todas las zonas en un bucle de captura.
    if (auto millidegrees = sysread::integer("/sys/class/thermal/thermal_zone0/temp")) {
        return static_cast<double>(*millidegrees) / 1000.0;
    }
    return 0.0;
}

} // namespace

std::string_view source_name(TelemetrySource source)
{
    switch (source) {
    case kSourceCpu:
        return "cpu";
    case kSourceMemory:
        return "memory";
    case kSourceDisk:
        return "disk";
    case kSourceNetwork:
        return "network";
    case kSourceProcess:
        return "process";
    case kSourceConnections:
        return "connections";
    case kSourceThermal:
        return "thermal";
    case kTelemetrySourceCount:
        break;
    }
    return "?";
}

TelemetrySource source_of_feature(uint32_t feature)
{
    switch (feature) {
    case kCpuBusyPct:
    case kCpuUserPct:
    case kCpuSystemPct:
    case kCpuIowaitPct:
    case kCtxtRate:
    case kProcsRunning:
    case kForkRate: // forks vive en /proc/stat, junto a la CPU
        return kSourceCpu;
    case kMemUsedPct:
        return kSourceMemory;
    case kDiskReadBps:
    case kDiskWriteBps:
        return kSourceDisk;
    case kNetRxBps:
    case kNetTxBps:
        return kSourceNetwork;
    case kLoad1:
    case kProcCount:
        return kSourceProcess;
    case kTcpConnCount:
        return kSourceConnections;
    case kThermalC:
        return kSourceThermal;
    default:
        return kSourceCpu;
    }
}

bool SourceSet::disable_by_name(std::string_view name)
{
    for (uint32_t s = 0; s < kTelemetrySourceCount; ++s) {
        if (source_name(static_cast<TelemetrySource>(s)) == name) {
            enabled[s] = false;
            return true;
        }
    }
    return false;
}

void compute_features(const TelemetrySnapshot &prev, const TelemetrySnapshot &curr, float *out)
{
    const double dt = static_cast<double>(curr.timestamp_ns - prev.timestamp_ns) / 1e9;

    // CPU: porcentajes sobre el total de jiffies del intervalo.
    auto busy_of = [](const TelemetrySnapshot &s) {
        return s.cpu_user + s.cpu_nice + s.cpu_system + s.cpu_irq + s.cpu_softirq + s.cpu_steal;
    };
    auto total_of = [](const TelemetrySnapshot &s) {
        return s.cpu_user + s.cpu_nice + s.cpu_system + s.cpu_idle + s.cpu_iowait + s.cpu_irq +
               s.cpu_softirq + s.cpu_steal;
    };
    const uint64_t total_delta = total_of(curr) - total_of(prev);
    auto pct = [&](uint64_t before, uint64_t after) {
        if (total_delta == 0 || after < before) {
            return 0.0F;
        }
        return static_cast<float>(100.0 * static_cast<double>(after - before) /
                                  static_cast<double>(total_delta));
    };

    out[kCpuBusyPct] = pct(busy_of(prev), busy_of(curr));
    out[kCpuUserPct] = pct(prev.cpu_user + prev.cpu_nice, curr.cpu_user + curr.cpu_nice);
    out[kCpuSystemPct] = pct(prev.cpu_system, curr.cpu_system);
    out[kCpuIowaitPct] = pct(prev.cpu_iowait, curr.cpu_iowait);

    out[kLoad1] = static_cast<float>(curr.load1);
    out[kMemUsedPct] =
        curr.mem_total_kb > 0
            ? static_cast<float>(100.0 * (1.0 - static_cast<double>(curr.mem_available_kb) /
                                                    static_cast<double>(curr.mem_total_kb)))
            : 0.0F;

    out[kDiskReadBps] = rate(prev.disk_read_sectors, curr.disk_read_sectors, dt) * kSectorBytes;
    out[kDiskWriteBps] = rate(prev.disk_write_sectors, curr.disk_write_sectors, dt) * kSectorBytes;
    out[kNetRxBps] = rate(prev.net_rx_bytes, curr.net_rx_bytes, dt);
    out[kNetTxBps] = rate(prev.net_tx_bytes, curr.net_tx_bytes, dt);

    out[kProcCount] = static_cast<float>(curr.proc_count);
    out[kForkRate] = rate(prev.forks, curr.forks, dt);
    out[kCtxtRate] = rate(prev.ctxt, curr.ctxt, dt);
    out[kProcsRunning] = static_cast<float>(curr.procs_running);
    out[kTcpConnCount] = static_cast<float>(curr.tcp_conn_count);
    out[kThermalC] = static_cast<float>(curr.thermal_c);
}

TelemetryReader::TelemetryReader()
    : disk_device_(detect_default_disk()), net_interface_(detect_default_interface())
{
}

TelemetryReader::TelemetryReader(std::string disk_device, std::string net_interface)
    : disk_device_(std::move(disk_device)), net_interface_(std::move(net_interface))
{
}

TelemetryReader::TelemetryReader(std::string disk_device, std::string net_interface,
                                 SourceSet sources)
    : disk_device_(std::move(disk_device)), net_interface_(std::move(net_interface)),
      sources_(sources)
{
}

bool TelemetryReader::read(TelemetrySnapshot &out) const
{
    out = TelemetrySnapshot{};
    out.timestamp_ns = 0; // el que llama pone el timestamp monotónico

    if (sources_.is_on(kSourceCpu)) {
        const std::vector<std::string> stat = sysread::lines("/proc/stat");
        if (stat.empty()) {
            return false; // sistema roto: /proc/stat es la lectura obligatoria
        }
        read_cpu(out);
    }
    if (sources_.is_on(kSourceDisk)) {
        read_disk(disk_device_, out);
    }
    if (sources_.is_on(kSourceNetwork)) {
        read_net(net_interface_, out);
    }
    if (sources_.is_on(kSourceMemory)) {
        read_mem(out);
    }
    if (sources_.is_on(kSourceProcess)) {
        read_load(out);
        out.proc_count = count_processes();
    }
    if (sources_.is_on(kSourceConnections)) {
        out.tcp_conn_count = count_lines_minus_header("/proc/net/tcp") +
                             count_lines_minus_header("/proc/net/tcp6");
    }
    if (sources_.is_on(kSourceThermal)) {
        out.thermal_c = read_thermal();
    }
    return true;
}

std::string detect_default_interface()
{
    std::string best;
    uint64_t best_rx = 0;
    for (const std::string &line : sysread::lines("/proc/net/dev")) {
        const size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        const std::string name = std::string(sysread::trim(std::string_view(line).substr(0, colon)));
        if (name == "lo") {
            continue;
        }
        const std::vector<std::string> f = split_fields(line.substr(colon + 1));
        if (f.empty()) {
            continue;
        }
        const uint64_t rx = to_u64(f[0]);
        if (rx >= best_rx) {
            best_rx = rx;
            best = name;
        }
    }
    return best.empty() ? "eth0" : best;
}

std::string detect_default_disk()
{
    // La primera entrada de diskstats que sea un disco entero (no una partición
    // ni un dispositivo loop/ram). Heurística sencilla: nombre que empieza por
    // mmcblk0, nvme0n1, sda... y sin sufijo de partición.
    for (const std::string &line : sysread::lines("/proc/diskstats")) {
        const std::vector<std::string> f = split_fields(line);
        if (f.size() < 3) {
            continue;
        }
        const std::string &name = f[2];
        if (name.rfind("mmcblk0", 0) == 0 && name.find('p') == std::string::npos) {
            return name;
        }
        if (name == "nvme0n1" || name == "sda") {
            return name;
        }
    }
    return "mmcblk0";
}

} // namespace p5hrt::stream
