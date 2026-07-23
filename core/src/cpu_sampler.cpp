#include "p5hrt/cpu_sampler.hpp"

#include "p5hrt/sysread.hpp"

#include <sstream>

namespace p5hrt {

namespace {

bool parse_cpu_line(const std::string &line, CpuTimes &times)
{
    std::istringstream stream(line);
    std::string label;
    if (!(stream >> label)) {
        return false;
    }
    // Los campos posteriores a steal (guest, guest_nice) ya estan contados
    // dentro de user y nice, asi que sumarlos duplicaria trabajo.
    stream >> times.user >> times.nice >> times.system >> times.idle >> times.iowait >>
        times.irq >> times.softirq >> times.steal;
    return true;
}

} // namespace

int64_t CpuTimes::total() const
{
    return user + nice + system + idle + iowait + irq + softirq + steal;
}

int64_t CpuTimes::busy() const
{
    return user + nice + system + irq + softirq + steal;
}

CpuSnapshot sample_cpu()
{
    CpuSnapshot snapshot;
    for (const std::string &line : sysread::lines("/proc/stat")) {
        if (line.rfind("cpu", 0) != 0) {
            break;
        }
        CpuTimes times;
        if (!parse_cpu_line(line, times)) {
            continue;
        }
        // "cpu" agregado primero, luego "cpu0", "cpu1"...
        if (line.size() > 3 && line[3] == ' ') {
            snapshot.aggregate = times;
        } else {
            snapshot.per_core.push_back(times);
        }
    }
    return snapshot;
}

namespace {

double percent(const CpuTimes &before, const CpuTimes &after)
{
    const int64_t total = after.total() - before.total();
    if (total <= 0) {
        return 0.0;
    }
    const int64_t busy = after.busy() - before.busy();
    return 100.0 * static_cast<double>(busy) / static_cast<double>(total);
}

} // namespace

CpuUtilization utilization(const CpuSnapshot &before, const CpuSnapshot &after)
{
    CpuUtilization result;
    if (before.per_core.size() != after.per_core.size()) {
        return result;
    }
    result.aggregate_percent = percent(before.aggregate, after.aggregate);
    result.per_core_percent.reserve(after.per_core.size());
    for (size_t core = 0; core < after.per_core.size(); ++core) {
        result.per_core_percent.push_back(percent(before.per_core[core], after.per_core[core]));
    }
    return result;
}

} // namespace p5hrt
