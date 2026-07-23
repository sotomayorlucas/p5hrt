#pragma once

#include "p5hrt/hef_session.hpp"
#include "p5hrt/hostinfo.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace p5hrt::bench {

// Estado de la maquina alrededor de una tanda. Se toma antes y despues para
// poder afirmar si la termica o la frecuencia se movieron durante la medicion.
struct HostSnapshot {
    std::vector<ThermalZone> thermal;
    ThrottleInfo throttle;
    std::vector<int64_t> cpu_khz;
    std::string governor;
};

struct ModelSummary {
    std::string hef_path;
    std::vector<EdgeInfo> inputs;
    std::vector<EdgeInfo> outputs;
    size_t input_bytes_per_frame = 0;
    size_t output_bytes_per_frame = 0;
    std::optional<size_t> async_queue_size;
};

HostSnapshot snapshot_host();
ModelSummary describe_model(HefSession &session, const std::string &hef_path);
std::string utc_timestamp();

// Fija el hilo actual a un nucleo. Devuelve false y rellena `error` si falla.
bool pin_to_cpu(int cpu, std::string &error);

} // namespace p5hrt::bench
