#include "harness.hpp"

#include "p5hrt/clock.hpp"

#include <sched.h>

#include <algorithm>
#include <atomic>
#include <chrono>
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

std::string status_text(hailo_status status)
{
    return std::to_string(static_cast<int>(status));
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

// Estado compartido entre el hilo que lanza y los hilos de callback de
// HailoRT. Los callbacks solo escriben la marca de tiempo de su slot; la
// latencia la calcula el productor despues de esperar el trabajo, de modo que
// el registro de muestras nunca se toca desde dos hilos.
struct AsyncContext {
    std::unique_ptr<std::atomic<uint64_t>[]> done_ns;
    std::atomic<size_t> failures{0};
};

class PhaseClock {
public:
    PhaseClock(size_t frame_target, double duration_seconds)
        : frame_target_(frame_target), duration_ns_(static_cast<uint64_t>(duration_seconds * 1e9)),
          start_ns_(monotonic_ns())
    {
    }

    bool wants_more(size_t launched) const
    {
        if (duration_ns_ > 0) {
            return monotonic_ns() - start_ns_ < duration_ns_;
        }
        return launched < frame_target_;
    }

    uint64_t start_ns() const { return start_ns_; }

private:
    size_t frame_target_;
    uint64_t duration_ns_;
    uint64_t start_ns_;
};

bool check_fingerprints(const HefSession &session, size_t used_slots, uint64_t &fingerprint)
{
    fingerprint = session.output_fingerprint(0);
    for (size_t slot = 1; slot < used_slots; ++slot) {
        if (session.output_fingerprint(slot) != fingerprint) {
            return false;
        }
    }
    return true;
}

PhaseResult run_sync_phase(HefSession &session, const RunOptions &options)
{
    PhaseResult result;
    result.mode = "sync";
    result.in_flight = 1;

    const auto timeout = std::chrono::milliseconds(options.timeout_ms);

    for (size_t frame = 0; frame < options.warmup_frames; ++frame) {
        const hailo_status status = session.configured().run(session.bindings(0), timeout);
        if (status != HAILO_SUCCESS) {
            result.error = "calentamiento sincrono fallo con status " + status_text(status);
            return result;
        }
    }

    LatencyRecorder recorder(options.max_samples);
    const ResourceUsage before = sample_resource_usage();
    PhaseClock clock(options.frames, options.duration_seconds);

    size_t frames = 0;
    while (clock.wants_more(frames)) {
        const uint64_t started = monotonic_ns();
        const hailo_status status = session.configured().run(session.bindings(0), timeout);
        const uint64_t finished = monotonic_ns();
        if (status != HAILO_SUCCESS) {
            result.error = "inferencia sincrona fallo en el fotograma " + std::to_string(frames) +
                           " con status " + status_text(status);
            break;
        }
        recorder.add(finished - started);
        ++frames;
    }

    const uint64_t elapsed = monotonic_ns() - clock.start_ns();
    result.usage = sample_resource_usage() - before;
    result.frames = frames;
    result.wall_seconds = static_cast<double>(elapsed) / 1e9;
    result.fps = result.wall_seconds > 0.0 ? static_cast<double>(frames) / result.wall_seconds : 0.0;
    result.latency = recorder.summarize();
    result.dropped_samples = recorder.dropped();
    result.hw_latency_us = session.hw_latency_us();
    result.fingerprints_agree = check_fingerprints(session, 1, result.fingerprint);
    return result;
}

// Un pase asincrono con `depth` trabajos en vuelo. El anillo de slots garantiza
// que nunca hay mas de `depth` pendientes: antes de reutilizar un slot se
// espera su trabajo anterior.
bool run_async_pass(HefSession &session, size_t depth, const RunOptions &options,
                    size_t frame_target, double duration_seconds, LatencyRecorder *recorder,
                    AsyncContext &context, size_t &completed, double &wall_seconds,
                    std::string &error)
{
    const auto timeout = std::chrono::milliseconds(options.timeout_ms);
    std::vector<hailort::AsyncInferJob> jobs(depth);
    std::vector<uint64_t> submitted_ns(depth, 0);
    std::vector<char> busy(depth, 0);

    completed = 0;
    size_t launched = 0;
    PhaseClock clock(frame_target, duration_seconds);

    auto reclaim = [&](size_t slot) -> bool {
        const hailo_status status = jobs[slot].wait(timeout);
        if (status != HAILO_SUCCESS) {
            error = "AsyncInferJob::wait fallo con status " + status_text(status);
            return false;
        }
        if (recorder != nullptr) {
            const uint64_t done = context.done_ns[slot].load(std::memory_order_acquire);
            recorder->add(done - submitted_ns[slot]);
        }
        busy[slot] = 0;
        ++completed;
        return true;
    };

    bool ok = true;
    while (true) {
        const size_t slot = launched % depth;
        if (busy[slot] != 0 && !reclaim(slot)) {
            ok = false;
            break;
        }
        if (!clock.wants_more(launched)) {
            break;
        }

        const hailo_status ready = session.configured().wait_for_async_ready(timeout, 1);
        if (ready != HAILO_SUCCESS) {
            error = "wait_for_async_ready fallo con status " + status_text(ready);
            ok = false;
            break;
        }

        submitted_ns[slot] = monotonic_ns();
        // La captura es un puntero y un entero de 32 bits: cabe en el
        // almacenamiento interno de std::function y no obliga a asignar por
        // fotograma. Es justo lo que este programa existe para vigilar.
        AsyncContext *const shared = &context;
        const uint32_t slot_index = static_cast<uint32_t>(slot);
        auto job = session.configured().run_async(
            session.bindings(slot),
            [shared, slot_index](const hailort::AsyncInferCompletionInfo &info) {
                shared->done_ns[slot_index].store(monotonic_ns(), std::memory_order_release);
                if (info.status != HAILO_SUCCESS) {
                    shared->failures.fetch_add(1, std::memory_order_relaxed);
                }
            });
        if (!job) {
            error = "run_async fallo con status " + status_text(job.status());
            ok = false;
            break;
        }
        jobs[slot] = std::move(job.release());
        busy[slot] = 1;
        ++launched;
    }

    // Drenaje en orden de lanzamiento.
    for (size_t offset = 0; offset < depth; ++offset) {
        const size_t slot = (launched + offset) % depth;
        if (busy[slot] != 0) {
            if (!reclaim(slot)) {
                ok = false;
            }
        }
    }

    wall_seconds = static_cast<double>(monotonic_ns() - clock.start_ns()) / 1e9;
    return ok;
}

PhaseResult run_async_phase(HefSession &session, size_t depth, const RunOptions &options)
{
    PhaseResult result;
    result.mode = "async";
    result.in_flight = depth;

    const std::optional<size_t> queue_size = session.async_queue_size();
    if (queue_size && depth > *queue_size) {
        result.error = "profundidad " + std::to_string(depth) +
                       " mayor que la cola asincrona de HailoRT (" + std::to_string(*queue_size) +
                       "); fase omitida";
        return result;
    }

    AsyncContext context;
    context.done_ns = std::make_unique<std::atomic<uint64_t>[]>(depth);
    for (size_t slot = 0; slot < depth; ++slot) {
        context.done_ns[slot].store(0, std::memory_order_relaxed);
    }

    std::string error;
    size_t completed = 0;
    double wall = 0.0;

    if (options.warmup_frames > 0) {
        if (!run_async_pass(session, depth, options, options.warmup_frames, 0.0, nullptr, context,
                            completed, wall, error)) {
            result.error = "calentamiento asincrono: " + error;
            return result;
        }
    }

    LatencyRecorder recorder(options.max_samples);
    const ResourceUsage before = sample_resource_usage();
    const bool ok = run_async_pass(session, depth, options, options.frames,
                                   options.duration_seconds, &recorder, context, completed, wall,
                                   error);
    result.usage = sample_resource_usage() - before;

    if (!ok) {
        result.error = error;
    }
    const size_t failures = context.failures.load(std::memory_order_relaxed);
    if (failures > 0) {
        const std::string message = std::to_string(failures) + " trabajos terminaron con error";
        result.error = result.error ? *result.error + "; " + message : message;
    }

    result.frames = completed;
    result.wall_seconds = wall;
    result.fps = wall > 0.0 ? static_cast<double>(completed) / wall : 0.0;
    result.latency = recorder.summarize();
    result.dropped_samples = recorder.dropped();
    result.hw_latency_us = session.hw_latency_us();
    result.fingerprints_agree = check_fingerprints(session, depth, result.fingerprint);
    return result;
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

} // namespace

bool RunReport::has_errors() const
{
    return std::any_of(phases.begin(), phases.end(),
                       [](const PhaseResult &phase) { return phase.error.has_value(); });
}

bool run(const RunOptions &options, RunReport &report, std::string &fatal_error)
{
    report.generated_at_utc = utc_timestamp();
    report.version = P5HRT_VERSION;
    report.git_commit = P5HRT_GIT_COMMIT;
    report.build_type = P5HRT_BUILD_TYPE;
    report.hailort_version = P5HRT_HAILORT_BUILD_VERSION;
    report.options = options;

    if (options.affinity_cpu >= 0 && !pin_to_cpu(options.affinity_cpu, fatal_error)) {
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

    report.model.hef_path = options.hef_path;
    report.model.inputs = session->inputs();
    report.model.outputs = session->outputs();
    report.model.input_bytes_per_frame = session->input_bytes_per_frame();
    report.model.output_bytes_per_frame = session->output_bytes_per_frame();
    report.model.async_queue_size = session->async_queue_size();

    report.before = snapshot_host();

    if (options.run_sync) {
        report.phases.push_back(run_sync_phase(*session, options));
    }
    if (options.run_async) {
        for (const size_t depth : options.in_flight) {
            report.phases.push_back(run_async_phase(*session, depth, options));
        }
    }

    report.after = snapshot_host();
    return true;
}

} // namespace p5hrt::direct
