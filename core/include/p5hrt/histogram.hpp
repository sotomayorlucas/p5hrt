#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace p5hrt {

// Histograma de latencias con cubos en escala log2, para percentiles
// aproximados en vivo sin retener muestras.
//
// A diferencia de LatencyRecorder -que guarda cada muestra para dar percentiles
// exactos en un benchmark-, esto es para métricas continuas del runtime: coste
// y memoria fijos, se puede tener uno por cliente y modelo sin preocuparse por
// cuántas inferencias lleven. El precio es que el percentil es aproximado, con
// una resolución relativa de un bit (el error de un percentil está acotado por
// el ancho de su cubo, que es proporcional al valor).
//
// Los cubos cubren de 1 ns a ~2^63 ns por el bit más significativo del valor.
// add() y percentile() no asignan.
class LatencyHistogram {
public:
    static constexpr size_t kBuckets = 64;

    void add(uint64_t nanoseconds);
    void merge(const LatencyHistogram &other);

    uint64_t count() const { return count_; }
    uint64_t min_ns() const { return count_ > 0 ? min_ : 0; }
    uint64_t max_ns() const { return max_; }
    double mean_ns() const { return count_ > 0 ? static_cast<double>(sum_) / static_cast<double>(count_) : 0.0; }

    // Percentil aproximado, fraction en [0,1]. Devuelve el límite inferior del
    // cubo donde cae, que subestima por menos del ancho del cubo.
    uint64_t percentile_ns(double fraction) const;

    void reset();

private:
    static size_t bucket_of(uint64_t value);

    std::array<uint64_t, kBuckets> buckets_{};
    uint64_t count_ = 0;
    uint64_t sum_ = 0;
    uint64_t min_ = 0;
    uint64_t max_ = 0;
};

} // namespace p5hrt
