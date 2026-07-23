#include "p5hrt/bench/context.hpp"

#include <sched.h>

#include <ctime>

namespace p5hrt::bench {

HostSnapshot snapshot_host()
{
    const HostInfo host = probe_host();
    HostSnapshot snapshot;
    snapshot.thermal = host.thermal;
    snapshot.throttle = host.throttle;
    for (const CpuCoreInfo &core : host.cpu.cores) {
        snapshot.cpu_khz.push_back(core.cur_khz.value_or(0));
        if (snapshot.governor.empty()) {
            snapshot.governor = core.governor.value_or("desconocido");
        }
    }
    return snapshot;
}

ModelSummary describe_model(HefSession &session, const std::string &hef_path)
{
    ModelSummary summary;
    summary.hef_path = hef_path;
    summary.inputs = session.inputs();
    summary.outputs = session.outputs();
    summary.input_bytes_per_frame = session.input_bytes_per_frame();
    summary.output_bytes_per_frame = session.output_bytes_per_frame();
    summary.async_queue_size = session.async_queue_size();
    return summary;
}

std::string utc_timestamp()
{
    const std::time_t seconds = std::time(nullptr);
    std::tm utc{};
    ::gmtime_r(&seconds, &utc);
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buffer;
}

bool pin_to_cpu(int cpu, std::string &error)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(static_cast<size_t>(cpu), &set);
    if (::sched_setaffinity(0, sizeof(set), &set) != 0) {
        error = "sched_setaffinity al nucleo " + std::to_string(cpu) + " fallo";
        return false;
    }
    return true;
}

} // namespace p5hrt::bench
