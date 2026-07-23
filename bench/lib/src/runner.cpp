#include "p5hrt/bench/runner.hpp"

#include "p5hrt/clock.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <memory>

namespace p5hrt::bench {

namespace {

std::string status_text(hailo_status status)
{
    return std::to_string(static_cast<int>(status));
}

void sleep_microseconds(double microseconds)
{
    if (microseconds <= 0.0) {
        return;
    }
    timespec request{};
    request.tv_sec = static_cast<time_t>(microseconds / 1e6);
    request.tv_nsec = static_cast<long>((microseconds - static_cast<double>(request.tv_sec) * 1e6) * 1000.0);
    ::nanosleep(&request, nullptr);
}

// Decide cuando parar y lleva el reloj de pared de la pasada.
class PassClock {
public:
    PassClock(size_t frame_target, double duration_seconds)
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

// Compartido con los hilos de callback de HailoRT. Los callbacks solo escriben
// la marca de tiempo de su slot; la latencia la calcula el productor tras
// esperar el trabajo, de modo que el registro de muestras nunca se toca desde
// dos hilos a la vez.
struct AsyncContext {
    std::unique_ptr<std::atomic<uint64_t>[]> done_ns;
    std::atomic<size_t> failures{0};
};

} // namespace

Runner::Runner(HefSession &session) : session_(session)
{
    // El origen se toma del slot 0 despues de que la sesion lo haya rellenado
    // de forma determinista, asi que todos los fotogramas preprocesan los
    // mismos bytes y la huella de salida sigue siendo comparable dentro de un
    // mismo nivel de preprocesamiento.
    sources_.reserve(session_.inputs().size());
    for (size_t edge = 0; edge < session_.inputs().size(); ++edge) {
        const size_t size = session_.input_size(edge);
        sources_.emplace_back(size, true);
        sources_.back().prefault();
        std::memcpy(sources_.back().data(), session_.input_data(0, edge), size);
    }
}

void Runner::restore_inputs()
{
    for (size_t slot = 0; slot < session_.slots(); ++slot) {
        for (size_t edge = 0; edge < sources_.size(); ++edge) {
            std::memcpy(session_.input_data(slot, edge), sources_[edge].data(),
                        session_.input_size(edge));
        }
    }
}

void Runner::prepare_slot(size_t slot)
{
    for (size_t edge = 0; edge < sources_.size(); ++edge) {
        preprocessor_->run(sources_[edge].data(), session_.input_data(slot, edge),
                           session_.input_size(edge));
    }
}

PassResult Runner::run(const PassOptions &options, bool measure)
{
    PassResult result;
    const size_t depth = options.mode == Mode::Sync ? 1 : options.depth;
    const auto timeout = std::chrono::milliseconds(options.timeout_ms);

    if (options.mode == Mode::Async) {
        const std::optional<size_t> queue_size = session_.async_queue_size();
        if (queue_size && depth > *queue_size) {
            result.error = "profundidad " + std::to_string(depth) +
                           " mayor que la cola asincrona de HailoRT (" +
                           std::to_string(*queue_size) + "); pasada omitida";
            return result;
        }
    }

    LatencyRecorder latency(measure ? options.max_samples : 1);
    LatencyRecorder prepare(measure && preprocessor_ != nullptr ? options.max_samples : 1);

    AsyncContext context;
    context.done_ns = std::make_unique<std::atomic<uint64_t>[]>(depth);
    for (size_t slot = 0; slot < depth; ++slot) {
        context.done_ns[slot].store(0, std::memory_order_relaxed);
    }

    std::vector<hailort::AsyncInferJob> jobs(depth);
    std::vector<uint64_t> submitted_ns(depth, 0);
    std::vector<char> busy(depth, 0);

    const ResourceUsage usage_before = sample_resource_usage();
    const CpuSnapshot cpu_before = sample_cpu();
    PassClock clock(options.frame_target, options.duration_seconds);

    size_t launched = 0;
    size_t completed = 0;
    bool ok = true;

    auto reclaim = [&](size_t slot) {
        const hailo_status status = jobs[slot].wait(timeout);
        if (status != HAILO_SUCCESS) {
            result.error = "AsyncInferJob::wait fallo con status " + status_text(status);
            return false;
        }
        if (measure) {
            const uint64_t done = context.done_ns[slot].load(std::memory_order_acquire);
            latency.add(done - submitted_ns[slot]);
        }
        busy[slot] = 0;
        ++completed;
        return true;
    };

    while (true) {
        const size_t slot = launched % depth;
        if (options.mode == Mode::Async && busy[slot] != 0 && !reclaim(slot)) {
            ok = false;
            break;
        }
        if (!clock.wants_more(launched)) {
            break;
        }

        if (preprocessor_ != nullptr) {
            const uint64_t prepare_start = monotonic_ns();
            prepare_slot(slot);
            if (measure) {
                prepare.add(monotonic_ns() - prepare_start);
            }
        }

        if (options.mode == Mode::Sync) {
            const uint64_t started = monotonic_ns();
            const hailo_status status = session_.configured().run(session_.bindings(0), timeout);
            const uint64_t finished = monotonic_ns();
            if (status != HAILO_SUCCESS) {
                result.error = "inferencia sincrona fallo en el fotograma " +
                               std::to_string(launched) + " con status " + status_text(status);
                ok = false;
                break;
            }
            if (measure) {
                latency.add(finished - started);
            }
            ++completed;
        } else {
            const hailo_status ready = session_.configured().wait_for_async_ready(timeout, 1);
            if (ready != HAILO_SUCCESS) {
                result.error = "wait_for_async_ready fallo con status " + status_text(ready);
                ok = false;
                break;
            }

            submitted_ns[slot] = monotonic_ns();
            AsyncContext *const shared = &context;
            const uint32_t slot_index = static_cast<uint32_t>(slot);
            auto job = session_.configured().run_async(
                session_.bindings(slot),
                [shared, slot_index](const hailort::AsyncInferCompletionInfo &info) {
                    shared->done_ns[slot_index].store(monotonic_ns(), std::memory_order_release);
                    if (info.status != HAILO_SUCCESS) {
                        shared->failures.fetch_add(1, std::memory_order_relaxed);
                    }
                });
            if (!job) {
                result.error = "run_async fallo con status " + status_text(job.status());
                ok = false;
                break;
            }
            jobs[slot] = std::move(job.release());
            busy[slot] = 1;
        }

        ++launched;

        if (options.burst_frames > 0 && launched % options.burst_frames == 0) {
            sleep_microseconds(options.burst_gap_us);
        }
    }

    if (options.mode == Mode::Async) {
        for (size_t offset = 0; offset < depth; ++offset) {
            const size_t slot = (launched + offset) % depth;
            if (busy[slot] != 0 && !reclaim(slot)) {
                ok = false;
            }
        }
    }

    result.wall_seconds = static_cast<double>(monotonic_ns() - clock.start_ns()) / 1e9;
    result.usage = sample_resource_usage() - usage_before;
    result.cpu = utilization(cpu_before, sample_cpu());
    result.frames = completed;
    result.fps = result.wall_seconds > 0.0
                     ? static_cast<double>(completed) / result.wall_seconds
                     : 0.0;

    if (measure) {
        result.latency = latency.summarize();
        result.dropped_samples = latency.dropped();
        if (preprocessor_ != nullptr) {
            result.prepare = prepare.summarize();
        }
    }

    result.failures = context.failures.load(std::memory_order_relaxed);
    if (result.failures > 0) {
        const std::string message =
            std::to_string(result.failures) + " trabajos terminaron con error";
        result.error = result.error ? *result.error + "; " + message : message;
    }
    if (!ok && !result.error) {
        result.error = "la pasada termino de forma anomala";
    }

    result.hw_latency_us = session_.hw_latency_us();
    result.fingerprint = session_.output_fingerprint(0);
    result.fingerprints_agree = true;
    for (size_t slot = 1; slot < depth; ++slot) {
        if (session_.output_fingerprint(slot) != result.fingerprint) {
            result.fingerprints_agree = false;
            break;
        }
    }
    return result;
}

} // namespace p5hrt::bench
