#pragma once

#include "mm_session.hpp"

#include "p5hrt/engine/engine.hpp"
#include "p5hrt/ipc/protocol.hpp"
#include "p5hrt/models/manifest.hpp"

#include <atomic>
#include <condition_variable>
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

    // Asigna un model_id/id de sesion reusando el de sesiones cerradas, para que
    // backends_ y las pasadas de step() del Engine queden acotados por la
    // concurrencia maxima y no crezcan con el total de sesiones (churn).
    uint32_t allocate_session_id();
    void release_session_id(uint32_t id);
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
    std::mutex id_mutex_;             // protege el asignador de ids
    std::vector<uint32_t> free_ids_;  // ids de sesiones cerradas, para reusar
    uint32_t next_new_id_ = 1;        // siguiente id nunca usado
    uint64_t start_ns_ = 0;          // marca de arranque, para el uptime de las métricas
    uint64_t complete_overflow_ = 0; // finalizaciones caidas (cliente no drena); bajo mutex_

    std::mutex clients_mutex_; // protege client_sockets_ y active_clients_
    std::vector<int> client_sockets_;
    // Hilos de cliente desprendidos: cada conexion libera su pila al terminar
    // (antes se acumulaban sin juntar hasta el apagado y fugaban ~16 kB por
    // conexion). El apagado espera con esta barrera a que todos acaben.
    int active_clients_ = 0;
    std::condition_variable clients_cv_;

    // Serializa la creacion de HefSession sobre la VDevice compartida: HailoRT
    // no admite configurar dos modelos a la vez.
    std::mutex device_mutex_;

    std::thread dispatcher_;
    std::atomic<bool> stop_{false};
    std::string group_id_ = "p5hrt-mm"; // VDevice compartida entre sesiones
};

} // namespace p5hrt::mm
