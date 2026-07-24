#pragma once

#include "p5hrt/engine/backend.hpp"
#include "p5hrt/metrics.hpp"
#include "p5hrt/scheduler/scheduler.hpp"
#include "p5hrt/trace.hpp"

#include <cstdint>
#include <functional>
#include <vector>

namespace p5hrt::engine {

// Solicitud entrante de un cliente. El tensor ya está en la memoria compartida
// del cliente; aquí solo viaja la metadata para planificar y trazar.
struct Submission {
    uint64_t request_id = 0;
    uint32_t client_id = 0;
    uint32_t model_id = 0;
    uint8_t priority = 0;
    uint64_t capture_ns = 0;  // origen de la muestra, en el cliente
    uint64_t enqueue_ns = 0;  // llegada al runtime
    uint64_t deadline_ns = 0; // 0 = sin plazo
    uint32_t token = 0;       // opaco; el daemon lo usa como slot de la arena
};

// Despachador multimodelo: el corazón de MVP 3. Ata el planificador, los
// backends de cada modelo, el trazado y las métricas en un único bucle de
// despacho que arbitra sobre todos los clientes y modelos.
//
// No tiene hilos ni cerrojos: el daemon lo llama bajo su cerrojo de control, en
// un bucle de step(). Toda la memoria se reserva al registrar los backends;
// submit/step no asignan.
class Engine {
public:
    struct Config {
        scheduler::Config sched;
        uint32_t queue_capacity = 256; // solicitudes pendientes a la vez
        size_t trace_capacity = 4096;  // trazas retenidas
        size_t metrics_pairs = 256;    // pares cliente x modelo con métricas
        size_t max_completions_per_step = 64;
        // Trabajos en vuelo simultáneos en toda la NPU, sumando modelos. 0 = sin
        // límite. Por debajo del número de solicitudes listas, es lo que hace
        // que el planificador tenga que elegir y la prioridad importe. MVP 0
        // midió que la profundidad útil de un modelo es 3-5; para varios
        // compartiendo el Hailo, un tope global acota la contención.
        uint32_t max_total_in_flight = 0;
    };

    explicit Engine(const Config &config);

    // Registra el backend de un modelo. Setup: puede asignar. El model_id del
    // backend indexa el resto.
    void add_backend(Backend *backend);
    // Retira el backend de un modelo (cliente que se va). Debe estar sin nada en
    // vuelo; las solicitudes pendientes de ese modelo dejan de poder lanzarse.
    void remove_backend(uint32_t model_id);
    void set_client_quota(uint32_t client_id, uint32_t quota);

    // Encola una solicitud. Devuelve false si la cola está llena o si su modelo
    // no tiene backend; en el primer caso lo cuenta como rechazo.
    bool submit(const Submission &submission);

    struct StepResult {
        uint32_t launched = 0;
        uint32_t completed = 0;
    };
    // Un paso del despacho: cosecha finalizaciones y lanza trabajo mientras haya
    // capacidad. El daemon lo llama en bucle. `now_ns` es el reloj monótono.
    StepResult step(uint64_t now_ns);

    // Callback por cada finalización, con su traza completa. Enruta el resultado
    // al cliente en el daemon.
    using ResultFn = std::function<void(const TraceRecord &)>;
    void on_result(ResultFn fn) { on_result_ = std::move(fn); }

    const TraceBuffer &traces() const { return traces_; }
    const MetricsTable &metrics() const { return metrics_; }
    const scheduler::Stats &scheduler_stats() const { return scheduler_.stats(); }
    uint32_t pending() const { return scheduler_.pending(); }    // en cola, sin lanzar
    uint32_t in_flight() const { return scheduler_.in_flight(); } // lanzados, sin terminar
    uint32_t active_model() const { return active_model_; }

private:
    struct RequestState {
        bool active = false;
        uint64_t request_id = 0;
        uint32_t client_id = 0;
        uint32_t model_id = 0;
        uint8_t priority = 0;
        int32_t status = 0;
        uint64_t capture_ns = 0;
        uint64_t enqueue_ns = 0;
        uint64_t schedule_ns = 0;
        uint64_t submit_ns = 0;
        uint32_t token = 0;
    };

    Backend *backend_for(uint32_t model_id) const;
    RequestState *state_for(uint64_t request_id);
    RequestState *free_state();

    Config config_;
    scheduler::Scheduler scheduler_;
    TraceBuffer traces_;
    MetricsTable metrics_;

    std::vector<Backend *> backends_;      // indexado por model_id
    std::vector<RequestState> requests_;   // pool de estado por solicitud en vuelo
    std::vector<uint8_t> model_available_; // reusado por step; indexado por model_id
    // Capacidad ya contabilizada en requests_ por cada model_id (marca de agua).
    // add_backend solo crece el pool cuando una ranura pide MAS que nunca, así
    // reañadir el mismo model_id (sesiones que reusan ranura) no lo hace crecer
    // sin límite. remove_backend no encoge: la marca de agua queda acotada por la
    // concurrencia máxima, no por el total de sesiones.
    std::vector<uint32_t> backend_capacity_;
    std::vector<Completion> completions_;  // buffer de cosecha, reusado

    uint32_t active_model_ = 0;
    ResultFn on_result_;
};

} // namespace p5hrt::engine
