#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace p5hrt {

// Timeline de una solicitud, de la captura al resultado. Es el "cada muestra
// puede seguirse desde la captura hasta el resultado" de MVP 3: cada marca es un
// instante monótono, y las diferencias dan el tiempo de cada etapa.
struct TraceRecord {
    uint64_t request_id = 0;
    uint32_t client_id = 0;
    uint32_t model_id = 0;
    uint8_t priority = 0;
    int32_t status = 0;  // 0 = éxito
    uint32_t token = 0;  // opaco para el Engine; el daemon lo usa como slot/arena

    uint64_t capture_ns = 0;  // origen de la muestra, en el cliente
    uint64_t enqueue_ns = 0;  // llegada al runtime
    uint64_t schedule_ns = 0; // elegida por el planificador
    uint64_t submit_ns = 0;   // lanzada a la NPU
    uint64_t complete_ns = 0; // fin de la inferencia

    bool ok() const { return status == 0; }
    // Etapas derivadas. Devuelven 0 si las marcas no están en orden (dato
    // ausente), en vez de un valor envuelto.
    uint64_t capture_to_enqueue_ns() const { return diff(capture_ns, enqueue_ns); }
    uint64_t queue_ns() const { return diff(enqueue_ns, schedule_ns); }
    uint64_t dispatch_ns() const { return diff(schedule_ns, submit_ns); }
    uint64_t inference_ns() const { return diff(submit_ns, complete_ns); }
    uint64_t total_ns() const { return diff(capture_ns, complete_ns); }

private:
    static uint64_t diff(uint64_t a, uint64_t b) { return b > a ? b - a : 0; }
};

// Anillo de las trazas más recientes. El daemon registra cada solicitud
// completada; p5hrtctl las consulta para seguir una muestra. Capacidad fija:
// record() no asigna.
class TraceBuffer {
public:
    explicit TraceBuffer(size_t capacity);

    void record(const TraceRecord &record);

    // Copia las hasta `max` trazas más recientes en `out`, la más reciente
    // primero. Devuelve cuántas copió.
    size_t recent(TraceRecord *out, size_t max) const;

    // Busca una traza por id entre las retenidas. Las viejas se pierden al dar
    // la vuelta el anillo, así que puede no encontrarla aunque existiera.
    bool find(uint64_t request_id, TraceRecord &out) const;

    uint64_t total_recorded() const { return total_; }
    size_t capacity() const { return records_.size(); }

private:
    std::vector<TraceRecord> records_;
    uint64_t total_ = 0; // total registradas, monótono
};

} // namespace p5hrt
