#pragma once

#include "mm_session.hpp"

#include "p5hrt/engine/engine.hpp"
#include "p5hrt/ipc/protocol.hpp"
#include "p5hrt/models/manifest.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace p5hrt::mm {

struct ServerOptions {
    std::string socket_path = "/run/p5hrt/p5hrtd.sock";
    std::string models_dir = "models";
    unsigned socket_mode = 0660;
    int dispatch_affinity_cpu = -1;
    uint32_t max_total_in_flight = 8; // tope global de trabajos en vuelo
};

// Daemon multimodelo y multicliente de MVP 3.
//
// Varios clientes concurrentes, cada uno con su sesión (segmento y modelo). Un
// único despachador central atiende a todos con el Engine: arbitra por
// prioridad, cuota y envejecimiento, y enruta cada resultado a su cliente. Los
// modelos comparten la VDevice; el planificador de HailoRT reparte el hardware.
//
// Un hilo de control por cliente (el socket), un hilo de despacho central.
// Un cerrojo protege el Engine y el mapa de sesiones; el despacho lo toma en
// cada iteración, las operaciones de control al añadir o quitar sesiones.
class Server {
public:
    explicit Server(ServerOptions options);
    ~Server();

    bool run(std::string &error);
    void request_stop();

private:
    void accept_loop();
    void serve_client(int socket);
    void dispatch_loop();

    bool open_session(int socket, const ipc::ReceivedMessage &message, std::string &error,
                      uint32_t *out_id);
    void close_session(uint32_t id);
    void reply_metrics(int socket);
    void reply_traces(int socket);

    ServerOptions options_;
    models::Registry registry_;

    int listen_fd_ = -1;
    int wake_fd_ = -1;       // saca al accept de su espera al parar
    int dispatch_wake_ = -1; // finalizaciones y envíos despiertan al despacho

    std::mutex mutex_; // protege engine_ y sessions_
    std::unique_ptr<engine::Engine> engine_;
    std::map<uint32_t, std::unique_ptr<MmSession>> sessions_;
    std::atomic<uint32_t> next_session_id_{1};
    uint64_t start_ns_ = 0; // marca de arranque, para el uptime de las métricas

    std::mutex clients_mutex_; // protege client_sockets_
    std::vector<int> client_sockets_;

    // Serializa la creacion de HefSession sobre la VDevice compartida: HailoRT
    // no admite configurar dos modelos a la vez.
    std::mutex device_mutex_;

    std::thread dispatcher_;
    std::atomic<bool> stop_{false};
    std::string group_id_ = "p5hrt-mm"; // VDevice compartida entre sesiones
};

} // namespace p5hrt::mm
