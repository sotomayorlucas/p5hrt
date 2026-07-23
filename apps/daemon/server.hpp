#pragma once

#include "session.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace p5hrt::daemon {

struct ServerOptions {
    std::string socket_path = "/run/p5hrt/p5hrtd.sock";
    std::string hef_path;
    std::string device_id;
    // Modo de permisos del socket. 0660: propietario y grupo, nadie mas.
    unsigned socket_mode = 0660;
    int dispatch_affinity_cpu = -1;
};

// El daemon. Escucha en el socket de control y atiende, en MVP 1, a un unico
// cliente cada vez: el propietario del Hailo es un solo proceso y un solo
// modelo. La estructura ya contempla varios clientes para no rehacerla en
// MVP 3, pero de momento se rechaza el segundo con un error claro.
class Server {
public:
    explicit Server(ServerOptions options);
    ~Server();

    bool run(std::string &error);
    void request_stop();

private:
    void serve_client(int socket);
    bool handle_hello(int socket, const ipc::ReceivedMessage &message, std::string &error);
    bool handle_open_session(int socket, const ipc::ReceivedMessage &message, std::string &error);
    bool handle_metrics(int socket, std::string &error);

    ServerOptions options_;
    int listen_fd_ = -1;
    int wake_fd_ = -1; // eventfd para sacar a accept() de su espera al parar
    std::atomic<bool> stop_{false};

    std::unique_ptr<ClientSession> active_session_;
    uint32_t next_client_id_ = 1;
};

} // namespace p5hrt::daemon
