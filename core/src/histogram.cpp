#include "p5hrt/histogram.hpp"

namespace p5hrt {

size_t LatencyHistogram::bucket_of(uint64_t value)
{
    if (value == 0) {
        return 0;
    }
    // Índice = posición del bit más significativo. __builtin_clzll cuenta ceros
    // a la izquierda; 63 - clz da el índice del bit alto.
    return static_cast<size_t>(63 - __builtin_clzll(value));
}

void LatencyHistogram::add(uint64_t nanoseconds)
{
    const size_t bucket = bucket_of(nanoseconds);
    ++buckets_[bucket];
    if (count_ == 0 || nanoseconds < min_) {
        min_ = nanoseconds;
    }
    if (nanoseconds > max_) {
        max_ = nanoseconds;
    }
    sum_ += nanoseconds;
    ++count_;
}

void LatencyHistogram::merge(const LatencyHistogram &other)
{
    for (size_t i = 0; i < kBuckets; ++i) {
        buckets_[i] += other.buckets_[i];
    }
    if (other.count_ > 0) {
        if (count_ == 0 || other.min_ < min_) {
            min_ = other.min_;
        }
        if (other.max_ > max_) {
            max_ = other.max_;
        }
    }
    sum_ += other.sum_;
    count_ += other.count_;
}

uint64_t LatencyHistogram::percentile_ns(double fraction) const
{
    if (count_ == 0) {
        return 0;
    }
    if (fraction <= 0.0) {
        return min_;
    }
    if (fraction >= 1.0) {
        return max_;
    }
    // Rango que hay que alcanzar por rango acumulado.
    const uint64_t target = static_cast<uint64_t>(fraction * static_cast<double>(count_));
    uint64_t cumulative = 0;
    for (size_t i = 0; i < kBuckets; ++i) {
        cumulative += buckets_[i];
        if (cumulative > target) {
            // Límite inferior del cubo i: 2^i ns (salvo el cubo 0, que incluye 0
            // y 1 ns). No baja del mínimo real observado.
            const uint64_t lower = i == 0 ? 0 : (uint64_t{1} << i);
            return lower < min_ ? min_ : lower;
        }
    }
    return max_;
}

void LatencyHistogram::reset()
{
    buckets_.fill(0);
    count_ = 0;
    sum_ = 0;
    min_ = 0;
    max_ = 0;
}

} // namespace p5hrt
