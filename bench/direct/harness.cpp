#include "harness.hpp"

#include "p5hrt/bench/runner.hpp"

#include <algorithm>
#include <ctime>
#include <memory>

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

namespace p5hrt::direct {

namespace {

PhaseResult run_phase(bench::Runner &runner, bench::Mode mode, size_t depth,
                      const RunOptions &options)
{
    PhaseResult result;
    result.mode = mode == bench::Mode::Sync ? "sync" : "async";
    result.in_flight = mode == bench::Mode::Sync ? 1 : depth;

    bench::PassOptions pass;
    pass.mode = mode;
    pass.depth = depth;
    pass.timeout_ms = options.timeout_ms;
    pass.max_samples = options.max_samples;

    if (options.warmup_frames > 0) {
        pass.frame_target = options.warmup_frames;
        const bench::PassResult warmup = runner.run(pass, false);
        if (warmup.error) {
            result.error = "calentamiento: " + *warmup.error;
            return result;
        }
    }

    pass.frame_target = options.frames;
    pass.duration_seconds = options.duration_seconds;
    const bench::PassResult measured = runner.run(pass, true);

    result.frames = measured.frames;
    result.wall_seconds = measured.wall_seconds;
    result.fps = measured.fps;
    result.latency = measured.latency;
    result.dropped_samples = measured.dropped_samples;
    result.hw_latency_us = measured.hw_latency_us;
    result.usage = measured.usage;
    result.fingerprint = measured.fingerprint;
    result.fingerprints_agree = measured.fingerprints_agree;
    result.error = measured.error;
    return result;
}

} // namespace

bool RunReport::has_errors() const
{
    return std::any_of(phases.begin(), phases.end(),
                       [](const PhaseResult &phase) { return phase.error.has_value(); });
}

bool run(const RunOptions &options, RunReport &report, std::string &fatal_error)
{
    report.generated_at_utc = bench::utc_timestamp();
    report.version = P5HRT_VERSION;
    report.git_commit = P5HRT_GIT_COMMIT;
    report.build_type = P5HRT_BUILD_TYPE;
    report.hailort_version = P5HRT_HAILORT_BUILD_VERSION;
    report.options = options;

    if (options.affinity_cpu >= 0 && !bench::pin_to_cpu(options.affinity_cpu, fatal_error)) {
        return false;
    }

    // Un unico modelo cargado para todas las fases, con tantos slots como la
    // profundidad maxima que se vaya a probar. Cargar y reservar una sola vez
    // mantiene fuera de las mediciones el coste de configuracion.
    size_t max_slots = 1;
    if (options.run_async) {
        for (const size_t depth : options.in_flight) {
            max_slots = std::max(max_slots, depth);
        }
    }

    SessionOptions session_options;
    session_options.hef_path = options.hef_path;
    session_options.device_id = options.device_id;
    session_options.batch_size = options.batch_size;
    session_options.slots = max_slots;
    session_options.aligned_buffers = options.aligned_buffers;
    session_options.dma_map = options.dma_map;
    session_options.prefault = options.prefault;
    session_options.measure_hw_latency = options.measure_hw_latency;
    session_options.use_scheduler = options.use_scheduler;

    std::unique_ptr<HefSession> session = HefSession::create(session_options, fatal_error);
    if (!session) {
        return false;
    }
    session->prepare_buffers(options.seed);

    report.model = bench::describe_model(*session, options.hef_path);

    // p5hrt-direct mide el suelo del hardware: nada de preprocesamiento.
    bench::Runner runner(*session);

    report.before = bench::snapshot_host();
    if (options.run_sync) {
        report.phases.push_back(run_phase(runner, bench::Mode::Sync, 1, options));
    }
    if (options.run_async) {
        for (const size_t depth : options.in_flight) {
            report.phases.push_back(run_phase(runner, bench::Mode::Async, depth, options));
        }
    }
    report.after = bench::snapshot_host();
    return true;
}

} // namespace p5hrt::direct
