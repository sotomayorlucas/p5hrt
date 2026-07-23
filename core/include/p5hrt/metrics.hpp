#pragma once

#include "p5hrt/histogram.hpp"
#include "p5hrt/trace.hpp"

#include <cstdint>
#include <vector>

namespace p5hrt {

// Métricas de un par (cliente, modelo): contadores e histogramas por etapa.
struct MetricsEntry {
    uint32_t client_id = 0;
    uint32_t model_id = 0;
    uint64_t submitted = 0;
    uint64_t completed = 0;
    uint64_t failed = 0;
    uint64_t rejected = 0; // rechazadas por cola llena antes de entrar

    LatencyHistogram queue;     // enqueue -> schedule
    LatencyHistogram inference; // submit -> complete
    LatencyHistogram total;     // capture -> complete
};

// Tabla de métricas por cliente y modelo. Capacidad fija de combinaciones; una
// vez vistos todos los pares (cliente, modelo), no asigna. Es lo que p5hrtctl
// consulta para las métricas por cliente y modelo de MVP 3.
class MetricsTable {
public:
    explicit MetricsTable(size_t max_pairs);

    void on_submit(uint32_t client_id, uint32_t model_id);
    void on_reject(uint32_t client_id, uint32_t model_id);
    // Actualiza contadores e histogramas a partir de una traza completada.
    void on_complete(const TraceRecord &record);

    const MetricsEntry *find(uint32_t client_id, uint32_t model_id) const;

    // Copia todas las entradas actuales. Devuelve cuántas.
    size_t snapshot(std::vector<MetricsEntry> &out) const;

    // Agregado sobre todos los pares, para un resumen global.
    MetricsEntry aggregate() const;

    size_t pairs() const { return entries_.size(); }

private:
    MetricsEntry *locate(uint32_t client_id, uint32_t model_id);

    std::vector<MetricsEntry> entries_;
    size_t max_pairs_;
};

} // namespace p5hrt
