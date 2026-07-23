#pragma once

#include "p5hrt/hef_session.hpp"
#include "p5hrt/hostinfo.hpp"
#include "p5hrt/resource_usage.hpp"
#include "p5hrt/stats.hpp"

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace p5hrt::direct {

struct RunOptions {
    std::string hef_path;
    std::string device_id;

    // Cuanto dura cada fase. Si duration_seconds es mayor que cero manda sobre
    // frames, y se aplica a cada fase por separado.
    size_t frames = 500;
    double duration_seconds = 0.0;
    size_t warmup_frames = 50;

    // Profundidades de cola a probar en asincrono.
    std::vector<size_t> in_flight{1, 2, 4, 8, 16};
    bool run_sync = true;
    bool run_async = true;

    uint16_t batch_size = 0;
    bool aligned_buffers = true;
    bool dma_map = true;
    bool prefault = true;
    bool measure_hw_latency = false;
    bool use_scheduler = false;

    int affinity_cpu = -1;
    uint64_t seed = 0x5EEDULL;
    size_t max_samples = 1000000;
    unsigned timeout_ms = 10000;
};

struct PhaseResult {
    std::string mode;
    size_t in_flight = 1;
    size_t frames = 0;
    double wall_seconds = 0.0;
    double fps = 0.0;
    LatencySummary latency;
    size_t dropped_samples = 0;
    std::optional<double> hw_latency_us;
    ResourceUsage usage;
    uint64_t fingerprint = 0;
    // Todos los slots reciben la misma entrada, asi que sus salidas deben
    // coincidir. Si no lo hacen, el paralelismo esta corrompiendo algo.
    bool fingerprints_agree = true;
    std::optional<std::string> error;
};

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

struct RunReport {
    int schema_version = 1;
    std::string generated_at_utc;
    std::string version;
    std::string git_commit;
    std::string build_type;
    std::string hailort_version;

    RunOptions options;
    ModelSummary model;
    HostSnapshot before;
    HostSnapshot after;
    std::vector<PhaseResult> phases;

    bool has_errors() const;
};

// Devuelve false y rellena `fatal_error` si ni siquiera se pudo abrir el
// modelo. Los fallos de una fase concreta se informan dentro de esa fase.
bool run(const RunOptions &options, RunReport &report, std::string &fatal_error);

void render_text(const RunReport &report, std::ostream &out);
void render_json(const RunReport &report, std::ostream &out);

} // namespace p5hrt::direct
