#include "server.hpp"

#include "p5hrt/clock.hpp"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace p5hrt::daemon {

namespace {

void log_line(const std::string &message)
{
    // Registro a stderr, sin contenido sensible: un tensor nunca llega hasta
    // aqui. systemd lo captura al journal.
    const std::string line = "p5hrtd: " + message + "\n";
    ::write(STDERR_FILENO, line.data(), line.size());
}

} // namespace

Server::Server(ServerOptions options) : options_(std::move(options)) {}

Server::~Server()
{
    active_session_.reset();
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
    }
    if (wake_fd_ >= 0) {
        ::close(wake_fd_);
    }
    ::unlink(options_.socket_path.c_str());
}

void Server::request_stop()
{
    stop_.store(true, std::memory_order_release);
    if (wake_fd_ >= 0) {
        const uint64_t one = 1;
        ::write(wake_fd_, &one, sizeof(one));
    }
}

bool Server::handle_hello(int socket, const ipc::ReceivedMessage &message, std::string &error)
{
    const auto *hello = message.as<ipc::HelloPayload>();
    if (hello == nullptr) {
        ipc::send_error(socket, EINVAL, "Hello con carga de tamano incorrecto");
        error = "Hello malformado";
        return false;
    }
    if (hello->protocol_version != ipc::kProtocolVersion) {
        ipc::send_error(socket, EPROTO, "version de protocolo incompatible");
        error = "cliente con protocolo " + std::to_string(hello->protocol_version);
        return false;
    }

    ipc::HelloAckPayload ack{};
    ack.protocol_version = ipc::kProtocolVersion;
    if (active_session_) {
        active_session_->describe_model(ack.model);
    }
    return ipc::send_message(socket, ipc::MessageType::HelloAck, &ack, sizeof(ack), nullptr, 0,
                             error);
}

bool Server::handle_open_session(int socket, const ipc::ReceivedMessage &message,
                                 std::string &error)
{
    const auto *request = message.as<ipc::OpenSessionPayload>();
    if (request == nullptr) {
        ipc::send_error(socket, EINVAL, "OpenSession con carga de tamano incorrecto");
        error = "OpenSession malformado";
        return false;
    }
    if (active_session_) {
        ipc::send_error(socket, EBUSY,
                        "el Hailo ya tiene un cliente; MVP 1 atiende a uno cada vez");
        // No es un error del daemon: se rechaza el segundo cliente pero se
        // sigue sirviendo al primero.
        return true;
    }

    auto session = std::make_unique<ClientSession>(next_client_id_, socket);
    std::string open_error;
    if (!session->open(options_.hef_path, options_.device_id, request->requested_slots,
                       request->requested_in_flight, options_.dispatch_affinity_cpu, open_error)) {
        ipc::send_error(socket, EIO, open_error);
        error = "no se pudo abrir la sesion: " + open_error;
        return false;
    }

    ipc::SessionReadyPayload ready{};
    int fds[3] = {-1, -1, -1};
    session->fill_session_ready(ready, fds);
    if (!ipc::send_message(socket, ipc::MessageType::SessionReady, &ready, sizeof(ready), fds, 3,
                           error)) {
        return false;
    }

    active_session_ = std::move(session);
    ++next_client_id_;
    log_line("sesion abierta para el cliente " + std::to_string(active_session_->id()) + " con " +
             std::to_string(ready.granted_slots) + " slots y " +
             std::to_string(ready.granted_in_flight) + " en vuelo");
    return true;
}

bool Server::handle_metrics(int socket, std::string &error)
{
    ipc::MetricsReplyPayload reply{};
    reply.clients_connected = active_session_ ? 1 : 0;
    reply.sessions_open = active_session_ ? 1 : 0;
    if (active_session_) {
        active_session_->collect_metrics(reply);
    }
    return ipc::send_message(socket, ipc::MessageType::MetricsReply, &reply, sizeof(reply), nullptr,
                             0, error);
}

void Server::serve_client(int socket)
{
    bool closing = false;
    while (!closing && !stop_.load(std::memory_order_acquire)) {
        ipc::ReceivedMessage message;
        std::string error;
        const ipc::ReceiveResult result = ipc::receive_message(socket, message, error);
        if (result == ipc::ReceiveResult::PeerClosed) {
            log_line("el cliente cerro la conexion");
            break;
        }
        if (result == ipc::ReceiveResult::Failed) {
            log_line("mensaje de control descartado: " + error);
            continue;
        }

        bool ok = true;
        switch (message.type) {
        case ipc::MessageType::Hello:
            ok = handle_hello(socket, message, error);
            break;
        case ipc::MessageType::OpenSession:
            ok = handle_open_session(socket, message, error);
            break;
        case ipc::MessageType::Metrics:
            ok = handle_metrics(socket, error);
            break;
        case ipc::MessageType::Close:
            log_line("el cliente pidio cerrar");
            // Salir del bucle, no de la funcion: la limpieza de la sesion vive
            // despues del bucle, y un `return` aqui la saltaria y dejaria el
            // Hailo tomado para siempre.
            closing = true;
            break;
        default:
            ipc::send_error(socket, EINVAL,
                            std::string("tipo de mensaje inesperado: ") +
                                ipc::message_type_name(message.type));
            break;
        }
        message.close_fds();
        if (!ok) {
            log_line("error atendiendo al cliente: " + error);
            break;
        }
    }

    // El cliente se fue. Si tenia la sesion activa, se para el hilo de despacho
    // (que drena los trabajos en vuelo) y se libera el Hailo para el siguiente.
    if (active_session_ && active_session_->socket() == socket) {
        log_line("cerrando la sesion del cliente " + std::to_string(active_session_->id()));
        active_session_.reset();
    }
}

bool Server::run(std::string &error)
{
    listen_fd_ = ipc::listen_on(options_.socket_path, options_.socket_mode, error);
    if (listen_fd_ < 0) {
        return false;
    }
    wake_fd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake_fd_ < 0) {
        error = std::string("eventfd fallo: ") + std::strerror(errno);
        return false;
    }

    log_line("escuchando en " + options_.socket_path + ", modelo " + options_.hef_path);

    while (!stop_.load(std::memory_order_acquire)) {
        pollfd fds[2];
        fds[0].fd = listen_fd_;
        fds[0].events = POLLIN;
        fds[1].fd = wake_fd_;
        fds[1].events = POLLIN;

        const int ready = ::poll(fds, 2, -1);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            error = std::string("poll del socket de escucha fallo: ") + std::strerror(errno);
            return false;
        }
        if ((fds[1].revents & POLLIN) != 0) {
            break; // request_stop()
        }
        if ((fds[0].revents & POLLIN) == 0) {
            continue;
        }

        const int client = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (client < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                continue;
            }
            log_line(std::string("accept fallo: ") + std::strerror(errno));
            continue;
        }
        // Un cliente cada vez, en linea. Basta para MVP 1 y mantiene el modelo
        // de concurrencia simple: el hilo de despacho de la sesion es el unico
        // que habla con la NPU.
        serve_client(client);
        ::close(client);
    }

    log_line("parada solicitada");
    active_session_.reset();
    return true;
}

} // namespace p5hrt::daemon
