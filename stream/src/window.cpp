#include "p5hrt/stream/window.hpp"

#include "p5hrt/clock.hpp"

namespace p5hrt::stream {

Windower::Windower(SampleHistory &history, WindowSpec spec)
    : history_(history),
      spec_(spec),
      tensor_(static_cast<size_t>(spec.count) * history.feature_count() * sizeof(float), true),
      timestamps_(static_cast<size_t>(spec.count) * sizeof(uint64_t), true),
      next_end_(spec.count)
{
    tensor_.prefault();
    timestamps_.prefault();
}

bool Windower::try_build(WindowResult &result)
{
    if (spec_.count == 0 || spec_.stride == 0) {
        return false;
    }

    const uint64_t appended = history_.total_appended();
    if (appended < next_end_) {
        return false; // aun no hay muestras nuevas suficientes
    }

    float *out = reinterpret_cast<float *>(tensor_.data());
    uint64_t *stamps = reinterpret_cast<uint64_t *>(timestamps_.data());

    uint32_t retries = 0;
    while (!history_.snapshot_last(spec_.count, out, stamps)) {
        ++retries;
        if (retries > spec_.max_retries) {
            ++torn_reads_;
            return false;
        }
    }

    // Cuantos limites de stride se han cruzado desde la ultima ventana. Si el
    // consumidor iba al dia es 1; si se retraso, mas de 1, y todos menos el
    // ultimo cuentan como descartados. Se avanza next_end_ para que la proxima
    // ventana quede un stride por delante de donde esta ahora la fuente.
    const uint64_t windows_due = 1 + (appended - next_end_) / spec_.stride;
    skipped_ += windows_due - 1;
    next_end_ += windows_due * spec_.stride;

    result.window_index = emitted_;
    result.oldest_sample_ns = stamps[0];
    result.newest_sample_ns = stamps[spec_.count - 1];
    result.built_at_ns = monotonic_ns();
    result.retries = retries;
    ++emitted_;
    return true;
}

} // namespace p5hrt::stream
