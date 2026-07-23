#pragma once

#include "p5hrt/hef_session.hpp"
#include "p5hrt/ipc/notifier.hpp"
#include "p5hrt/ipc/protocol.hpp"
#include "p5hrt/ipc/session_view.hpp"
#include "p5hrt/ipc/shared_segment.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace p5hrt::daemon {

struct SessionMetrics {
    std::atomic<uint64_t> submitted{0};
    std::atomic<uint64_t> completed{0};
    std::atomic<uint64_t> failed{0};
    // Tiempo de pared con al menos un trabajo en vuelo. Es ocupacion real del
    // dispositivo, no la suma de residencias por trabajo, que se solaparia y
    // pasaria del 100 % con varios en vuelo.
    std::atomic<uint64_t> busy_ns{0};
    std::atomic<uint32_t> in_flight{0};
};

// Una sesion de cliente: su segmento compartido, sus despertadores y el hilo
// que despacha sus envios a la NPU.
//
// El daemon posee el segmento, no el cliente. Si el cliente muere con trabajos
// en vuelo, el mapeo del daemon sigue vivo y el DMA en curso apunta a memoria
// valida; el hilo de despacho detecta el cierre del socket y drena antes de
// soltar nada.
//
// Un solo modelo, un solo cliente (MVP 1): el HefSession vive en la sesion y su
// destruccion libera el Hailo. Cuando MVP 3 traiga varios clientes, el modelo
// subira de nivel y la sesion pasara a compartirlo.
class ClientSession {
public:
    ClientSession(uint32_t id, int socket);
    ~ClientSession();

    ClientSession(const ClientSession &) = delete;
    ClientSession &operator=(const ClientSession &) = delete;

    uint32_t id() const { return id_; }
    int socket() const { return socket_; }

    // Carga el modelo, crea el segmento con los bindings apuntando a sus arenas
    // y arranca el hilo de despacho. Devuelve false y rellena `error` si algo
    // falla; en ese caso la sesion queda inutilizable pero destruible.
    bool open(const std::string &hef_path, const std::string &device_id, uint32_t requested_slots,
              uint32_t requested_in_flight, int affinity_cpu, std::string &error);

    // Rellena la respuesta de control y devuelve los descriptores a enviar al
    // cliente por SCM_RIGHTS.
    void fill_session_ready(ipc::SessionReadyPayload &payload, int fds[3]) const;

    void describe_model(ipc::ModelDescription &model) const;
    void collect_metrics(ipc::MetricsReplyPayload &reply) const;

    // Pide al hilo de despacho que pare y lo espera. Idempotente.
    void stop();

    bool running() const { return running_.load(std::memory_order_acquire); }

    // Estado de un trabajo en vuelo, indexado por slot. El cliente garantiza
    // que no reutiliza un slot mientras esta en vuelo, asi que el slot
    // identifica el trabajo sin ambiguedad.
    struct InFlight {
        bool active = false;
        uint32_t sequence = 0;
        uint64_t enqueue_ns = 0;
        uint64_t submit_ns = 0;
        std::atomic<uint64_t> complete_ns{0};
        std::atomic<int32_t> status{0};
        std::atomic<bool> done{false};
    };

private:
    void dispatch_loop();
    size_t reap_completed();
    bool launch_pending();
    void drain_in_flight();

    uint32_t id_;
    int socket_;
    int affinity_cpu_ = -1;

    // Orden de declaracion pensado para la destruccion (inversa): el segmento
    // se declara antes que el modelo para que el modelo, que tiene DMA mapeado
    // sobre la memoria del segmento, se destruya primero y deshaga los mapeos
    // antes de que se libere esa memoria.
    ipc::SharedSegment segment_;
    std::unique_ptr<HefSession> model_;
    ipc::SessionView view_;
    ipc::Notifier submit_notifier_;   // cliente -> daemon
    ipc::Notifier complete_notifier_; // daemon -> cliente
    // Interno: los callbacks de HailoRT lo senalan al terminar un trabajo, para
    // que el hilo de despacho despierte sin sondear.
    ipc::Notifier completion_wakeup_;

    ExternalArenas arenas_{};
    uint32_t granted_slots_ = 0;
    uint32_t granted_in_flight_ = 0;

    std::vector<InFlight> jobs_;
    std::vector<hailort::AsyncInferJob> hailo_jobs_;
    uint32_t in_flight_now_ = 0;
    // Instante en que in_flight_now_ paso de 0 a 1; al volver a 0 se acumula el
    // intervalo en metrics_.busy_ns.
    uint64_t busy_since_ns_ = 0;

    std::thread dispatcher_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};

    SessionMetrics metrics_;
    uint64_t started_ns_ = 0;
};

} // namespace p5hrt::daemon
