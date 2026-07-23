#pragma once

#include "p5hrt/bench/context.hpp"
#include "p5hrt/bench/runner.hpp"
#include "p5hrt/cpu_sampler.hpp"
#include "p5hrt/resource_usage.hpp"
#include "p5hrt/stats.hpp"

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace p5hrt::suite {

struct SuiteOptions {
    std::string hef_path;
    std::string device_id;

    // La matriz de medicion: cada combinacion de profundidad y coste de
    // preprocesamiento es una celda, y cada celda se repite `repeat` veces.
    std::vector<size_t> in_flight{1, 2, 3, 4};
    std::vector<size_t> preprocess_passes{0};
    size_t repeat = 3;
    bool include_sync = false;

    size_t frames = 800;
    double duration_seconds = 0.0;
    size_t warmup_frames = 150;

    // Carga por rafagas. burst_frames == 0 significa carga constante.
    size_t burst_frames = 0;
    double burst_gap_us = 0.0;

    uint16_t batch_size = 0;
    int affinity_cpu = -1;
    bool measure_hw_latency = true;
    unsigned timeout_ms = 10000;
    size_t max_samples = 1000000;
    uint64_t seed = 0x5EEDULL;
};

// Una ejecucion concreta dentro de una celda.
struct RunSample {
    double fps = 0.0;
    double wall_seconds = 0.0;
    size_t frames = 0;
    LatencySummary latency;
    std::optional<LatencySummary> prepare;
    std::optional<double> hw_latency_us;
    size_t dropped_samples = 0;
    ResourceUsage usage;
    CpuUtilization cpu;
    uint64_t fingerprint = 0;
    bool fingerprints_agree = true;
    std::optional<std::string> error;
};

struct Aggregate {
    double mean = 0.0;
    double min = 0.0;
    double max = 0.0;
    // (max - min) / media. Es la cifra que dice si una medicion sirve como
    // criterio de regresion o es ruido.
    double spread_percent = 0.0;
};

struct Cell {
    std::string mode;
    size_t depth = 1;
    size_t preprocess_passes = 0;
    std::vector<RunSample> runs;

    size_t ok_runs = 0;
    Aggregate fps;
    Aggregate p50_us;
    Aggregate p99_us;
    double prepare_p50_us = 0.0;
    double cpu_percent = 0.0;
    // Microsegundos de CPU del proceso por fotograma: el coste de host real.
    double host_us_per_frame = 0.0;
    double hw_latency_us = 0.0;
    // Todas las repeticiones dieron la misma huella de salida.
    bool fingerprint_stable = true;
};

struct SuiteReport {
    int schema_version = 1;
    std::string generated_at_utc;
    std::string version;
    std::string git_commit;
    std::string build_type;
    std::string hailort_version;

    SuiteOptions options;
    bench::ModelSummary model;
    bench::HostSnapshot before;
    bench::HostSnapshot after;
    std::vector<Cell> cells;
    std::vector<std::string> warnings;

    bool has_errors() const;
};

// `progress`, si no es nullptr, recibe una linea por celda terminada para que
// una tanda larga no parezca colgada.
bool run(const SuiteOptions &options, SuiteReport &report, std::string &fatal_error,
         std::ostream *progress);

void render_text(const SuiteReport &report, std::ostream &out);
void render_json(const SuiteReport &report, std::ostream &out);

} // namespace p5hrt::suite
