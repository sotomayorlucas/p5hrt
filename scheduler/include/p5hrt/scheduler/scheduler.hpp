#pragma once

#include <cstdint>
#include <vector>

// Planificador multimodelo de MVP 3.
//
// Dado un conjunto de solicitudes de inferencia pendientes -de varios modelos y
// varios clientes- decide cuál corre a continuación en el único Hailo. Es lógica
// pura y determinista: no habla con el dispositivo, no tiene hilos ni cerrojos,
// y no asigna memoria después de construirse. El daemon lo llama bajo su propio
// cerrojo de control.
//
// El roadmap pide "un algoritmo sencillo y determinista, nada inteligente antes
// de tener evidencia de que hace falta". Éste es: prioridad con envejecimiento
// para que ninguna solicitud muera de hambre, cuota de trabajos en vuelo por
// cliente para que uno lento no bloquee a los demás, y una preferencia suave por
// el modelo ya activo para no reconfigurar el Hailo sin necesidad.
namespace p5hrt::scheduler {

struct Request {
    uint64_t id = 0;         // identificador único de la solicitud
    uint32_t model_id = 0;   // qué modelo la atiende
    uint32_t client_id = 0;  // quién la envió
    uint8_t priority = 0;    // 0..255, mayor = más importante
    uint64_t enqueue_ns = 0; // instante de llegada, reloj monótono
    uint64_t deadline_ns = 0; // plazo recomendado; 0 = sin plazo
};

struct Config {
    // Cada cuánto tiempo de espera sube un escalón la prioridad efectiva. Es la
    // agresividad del antienvejecimiento: más pequeño, antes rescata a una
    // solicitud postergada. Con el peso interno de prioridad (16 escalones por
    // nivel), 10 ms de cuanto dan ~160 ms para subir un nivel y una ventana de
    // starvation máxima de ~1.3 s sobre 8 niveles de prioridad.
    uint64_t aging_quantum_ns = 10'000'000;
    // Bonus a la prioridad efectiva por coincidir con el modelo ya activo. Un
    // valor pequeño agrupa solicitudes del mismo modelo sin dejar que la
    // agrupación pese más que la prioridad o el envejecimiento.
    uint32_t active_model_bonus = 1;
    // Trabajos en vuelo simultáneos por cliente. Impide que un cliente
    // monopolice el pipeline; el resto sigue avanzando.
    uint32_t default_client_quota = 4;
};

struct Stats {
    uint64_t submitted = 0;
    uint64_t scheduled = 0;
    uint64_t completed = 0;
    uint64_t rejected_full = 0;   // rechazadas por cola llena
    uint64_t deadline_missed = 0; // planificadas después de su plazo
    uint64_t max_wait_ns = 0;     // espera máxima observada al planificar
};

class Scheduler {
public:
    // `capacity` es el máximo de solicitudes pendientes a la vez. submit falla
    // si se supera (backpressure). Se reserva todo aquí: pick/submit/complete no
    // asignan.
    explicit Scheduler(uint32_t capacity, const Config &config = {});

    void set_client_quota(uint32_t client_id, uint32_t quota);

    // Encola una solicitud. Devuelve false si la cola está llena.
    bool submit(const Request &request);

    // Elige la siguiente a ejecutar dado el instante actual y el modelo activo
    // (el que está cargado/configurado ahora; 0 si ninguno). Devuelve false si
    // no hay ninguna elegible -no hay pendientes, todas son de clientes que ya
    // están en su cuota, o de modelos sin capacidad-. Al elegir, la marca en
    // vuelo.
    //
    // `model_available`, si no es nullptr, es un vector indexado por model_id:
    // un cero (o un id fuera de rango) marca un modelo sin slots libres, cuyas
    // solicitudes se saltan. Lo usa el despachador para no elegir trabajo que no
    // podría lanzar. nullptr = todos disponibles.
    bool pick(uint64_t now_ns, uint32_t active_model, Request &out,
              const std::vector<uint8_t> *model_available = nullptr);

    // Notifica que una solicitud ya planificada terminó, liberando cuota del
    // cliente. `client_id` es el de la solicitud devuelta por pick.
    void complete(uint32_t client_id);

    // Cancela una solicitud pendiente aún no planificada. Devuelve true si
    // estaba y se quitó.
    bool cancel(uint64_t request_id);

    uint32_t pending() const { return pending_count_; }
    uint32_t in_flight() const { return in_flight_total_; }
    const Stats &stats() const { return stats_; }

    // Prioridad efectiva de una solicitud en un instante, expuesta para las
    // pruebas: base + escalones de envejecimiento + bonus de modelo activo.
    uint64_t effective_priority(const Request &request, uint64_t now_ns,
                                uint32_t active_model) const;

private:
    struct Slot {
        Request request;
        bool active = false;
    };

    uint32_t client_in_flight(uint32_t client_id) const;
    uint32_t client_quota(uint32_t client_id) const;
    void adjust_in_flight(uint32_t client_id, int delta);

    Config config_;
    std::vector<Slot> slots_;
    uint32_t pending_count_ = 0;
    uint32_t in_flight_total_ = 0;

    // Cuotas y trabajos en vuelo por cliente. Vector denso indexado por
    // client_id pequeño; los clientes se numeran desde 1 en el daemon.
    std::vector<uint32_t> client_in_flight_;
    std::vector<uint32_t> client_quota_;

    Stats stats_;
};

} // namespace p5hrt::scheduler
