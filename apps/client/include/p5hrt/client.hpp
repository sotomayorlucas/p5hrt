#pragma once

#include "p5hrt/ipc/notifier.hpp"
#include "p5hrt/ipc/session_view.hpp"
#include "p5hrt/ipc/shared_segment.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace p5hrt {

// Cliente de libp5hrt: se conecta al daemon, abre una sesion y envia
// inferencias por memoria compartida.
//
// Envuelve el plano de control (socket) y el de datos (anillos + arenas). El
// que la usa escribe el tensor de entrada en el buffer que devuelve
// input_buffer(), encola el slot y recoge la finalizacion. En ningun momento se
// copia ni se serializa el tensor.
class Client {
public:
    struct ModelInfo {
        std::string name;
        uint64_t input_bytes_per_frame = 0;
        uint64_t output_bytes_per_frame = 0;
        uint32_t max_slots = 0;
        uint32_t max_in_flight = 0;
        // Cuantización de la entrada del modelo, para preparar el tensor.
        float input_qp_scale = 1.0F;
        float input_qp_zp = 0.0F;
        float input_limvals_min = 0.0F;
        float input_limvals_max = 255.0F;
    };

    struct Completion {
        uint32_t slot = 0;
        uint32_t sequence = 0;
        int32_t status = 0;
        uint64_t enqueue_ns = 0;
        uint64_t submit_ns = 0;
        uint64_t complete_ns = 0;
        bool ok() const { return status == 0; }
    };

    struct Metrics {
        uint64_t frames_submitted = 0;
        uint64_t frames_completed = 0;
        uint64_t frames_failed = 0;
        uint64_t submit_overflow = 0;
        uint64_t complete_overflow = 0;
        uint64_t uptime_ns = 0;
        uint64_t busy_ns = 0;
        uint32_t in_flight_now = 0;
        uint32_t submit_queue_depth = 0;
        uint32_t clients_connected = 0;
        uint32_t sessions_open = 0;
        uint64_t rss_kb = 0;           // RSS del daemon
        uint64_t total_p50_ns = 0;     // latencia captura -> fin (daemon)
        uint64_t total_p90_ns = 0;
        uint64_t total_p99_ns = 0;
        uint64_t total_max_ns = 0;
        uint64_t inference_p50_ns = 0; // NPU
        uint64_t inference_p99_ns = 0;
    };

    Client() = default;
    ~Client();

    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;

    // Se conecta y hace el saludo. Devuelve false y rellena `error` si falla.
    bool connect(const std::string &socket_path, std::string &error);

    // Abre la sesion: recibe el segmento y los despertadores, y los mapea.
    // `model` elige el modelo por su id de manifiesto (vacio: el unico cargado);
    // `priority` es la prioridad por defecto (0: la del manifiesto). El daemon
    // de un modelo de MVP 1 ignora ambos.
    bool open_session(uint32_t requested_slots, uint32_t requested_in_flight, std::string &error,
                      const std::string &model = "", uint8_t priority = 0);

    const ModelInfo &model() const { return model_; }
    uint32_t granted_slots() const { return granted_slots_; }
    uint32_t granted_in_flight() const { return granted_in_flight_; }

    // Buffer de entrada de un slot: aqui se escribe el tensor antes de encolar.
    uint8_t *input_buffer(uint32_t slot);
    const uint8_t *output_buffer(uint32_t slot) const;
    uint64_t input_size() const { return model_.input_bytes_per_frame; }
    uint64_t output_size() const { return model_.output_bytes_per_frame; }

    // Encola el slot para inferencia. `sequence` lo elige quien llama y vuelve
    // intacto en la finalizacion. Devuelve false si el anillo de envio esta
    // lleno (backpressure): el que llama decide si reintenta o descarta.
    bool submit(uint32_t slot, uint32_t sequence, uint64_t enqueue_ns);

    // Recoge una finalizacion sin bloquear. Devuelve false si no hay ninguna.
    bool try_receive(Completion &completion);

    // Espera hasta `timeout_ms` a que haya una finalizacion. timeout negativo
    // espera indefinidamente. Devuelve false si vence el plazo.
    // Espera una finalizacion. Antes de dormir en el eventfd, si spin_us > 0,
    // sondea el anillo en un bucle apretado hasta spin_us microsegundos: como la
    // finalizacion llega ~el tiempo de inferencia despues del envio, ese sondeo
    // la caza sin syscall y sin la latencia de despertar, que es de donde sale el
    // tail p99/max del extremo a extremo. Fuera de esa ventana cae al bloqueo,
    // asi que en reposo no quema CPU. spin_us = 0 mantiene el comportamiento
    // anterior (bloquear directamente).
    bool wait_completion(Completion &completion, int timeout_ms, uint32_t spin_us = 0);

    // Despierta al daemon si estaba dormido. Se llama tras uno o varios submit.
    void notify_daemon();

    struct Trace {
        uint64_t request_id = 0;
        uint32_t client_id = 0;
        uint32_t model_id = 0;
        uint32_t priority = 0;
        int32_t status = 0;
        uint64_t queue_ns = 0;
        uint64_t inference_ns = 0;
        uint64_t total_ns = 0;
    };

    std::optional<Metrics> query_metrics(std::string &error);
    std::optional<std::vector<Trace>> query_traces(std::string &error);

    void close();

private:
    int socket_ = -1;
    ipc::SharedSegment segment_;
    ipc::SessionView view_;
    ipc::Notifier submit_notifier_;   // cliente -> daemon
    ipc::Notifier complete_notifier_; // daemon -> cliente
    ModelInfo model_;
    uint32_t granted_slots_ = 0;
    uint32_t granted_in_flight_ = 0;
    bool session_open_ = false;
};

} // namespace p5hrt
