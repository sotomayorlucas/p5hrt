#include "p5hrt/stats.hpp"

#include <algorithm>
#include <cmath>

namespace p5hrt {

namespace {

// Percentil por rango mas cercano sobre las muestras ya ordenadas. Sin
// interpolacion: con miles de muestras la diferencia es irrelevante y el
// resultado siempre es una latencia que ocurrio de verdad.
double percentile_us(const std::vector<uint64_t> &sorted, double fraction)
{
    if (sorted.empty()) {
        return 0.0;
    }
    const double rank = fraction * static_cast<double>(sorted.size());
    size_t index = static_cast<size_t>(std::ceil(rank));
    if (index == 0) {
        index = 1;
    }
    if (index > sorted.size()) {
        index = sorted.size();
    }
    return static_cast<double>(sorted[index - 1]) / 1000.0;
}

} // namespace

LatencyRecorder::LatencyRecorder(size_t capacity)
{
    samples_.reserve(capacity);
}

void LatencyRecorder::add(uint64_t nanoseconds)
{
    if (samples_.size() == samples_.capacity()) {
        ++dropped_;
        return;
    }
    samples_.push_back(nanoseconds);
}

LatencySummary LatencyRecorder::summarize()
{
    LatencySummary summary;
    summary.count = samples_.size();
    if (samples_.empty()) {
        return summary;
    }

    std::sort(samples_.begin(), samples_.end());

    double sum = 0.0;
    for (const uint64_t sample : samples_) {
        sum += static_cast<double>(sample);
    }
    const double mean_ns = sum / static_cast<double>(samples_.size());

    double variance = 0.0;
    for (const uint64_t sample : samples_) {
        const double deviation = static_cast<double>(sample) - mean_ns;
        variance += deviation * deviation;
    }
    variance /= static_cast<double>(samples_.size());

    summary.min_us = static_cast<double>(samples_.front()) / 1000.0;
    summary.max_us = static_cast<double>(samples_.back()) / 1000.0;
    summary.mean_us = mean_ns / 1000.0;
    summary.stddev_us = std::sqrt(variance) / 1000.0;
    summary.p50_us = percentile_us(samples_, 0.50);
    summary.p90_us = percentile_us(samples_, 0.90);
    summary.p95_us = percentile_us(samples_, 0.95);
    summary.p99_us = percentile_us(samples_, 0.99);
    return summary;
}

} // namespace p5hrt
