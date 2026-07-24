#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace p5hrt {

struct LatencySummary {
    size_t count = 0;
    double min_us = 0.0;
    double max_us = 0.0;
    double mean_us = 0.0;
    double stddev_us = 0.0;
    double p50_us = 0.0;
    double p90_us = 0.0;
    double p95_us = 0.0;
    double p99_us = 0.0;
};

// Registro de latencias con capacidad fija.
//
// Guarda las muestras crudas en lugar de agregarlas al vuelo: los percentiles
// altos son el objeto del ejercicio y un histograma con cubos elegidos a priori
// los distorsiona justo donde importa. La reserva se hace en el constructor
// para que add() no asigne nunca.
class LatencyRecorder {
public:
    explicit LatencyRecorder(size_t capacity);

    void add(uint64_t nanoseconds);

    size_t recorded() const { return samples_.size(); }
    // Muestras que no cupieron. Distinto de cero significa que los percentiles
    // describen solo el principio de la tanda, y hay que decirlo.
    size_t dropped() const { return dropped_; }

    // Ordena las muestras en sitio; llamar solo cuando la medicion ha terminado.
    LatencySummary summarize();

    // Acceso a las muestras crudas, para volcarlas (p.ej. el sensor por jitter).
    const std::vector<uint64_t> &samples() const { return samples_; }

private:
    std::vector<uint64_t> samples_;
    size_t dropped_ = 0;
};

} // namespace p5hrt
