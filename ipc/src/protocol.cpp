#include "p5hrt/ipc/protocol.hpp"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace p5hrt::ipc {

namespace {

std::string errno_text(const std::string &what)
{
    return what + " fallo: " + std::strerror(errno);
}

bool fill_address(const std::string &path, sockaddr_un &address, std::string &error)
{
    std::memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) {
        error = "la ruta del socket excede " + std::to_string(sizeof(address.sun_path) - 1) +
                " caracteres: " + path;
        return false;
    }
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    return true;
}

} // namespace

void ReceivedMessage::close_fds()
{
    for (size_t i = 0; i < fd_count; ++i) {
        if (fds[i] >= 0) {
            ::close(fds[i]);
            fds[i] = -1;
        }
    }
    fd_count = 0;
}

const char *message_type_name(MessageType type)
{
    switch (type) {
    case MessageType::Hello:
        return "Hello";
    case MessageType::HelloAck:
        return "HelloAck";
    case MessageType::OpenSession:
        return "OpenSession";
    case MessageType::SessionReady:
        return "SessionReady";
    case MessageType::Metrics:
        return "Metrics";
    case MessageType::MetricsReply:
        return "MetricsReply";
    case MessageType::Close:
        return "Close";
    case MessageType::Error:
        return "Error";
    case MessageType::TraceQuery:
        return "TraceQuery";
    case MessageType::TraceReply:
        return "TraceReply";
    }
    return "desconocido";
}

bool send_message(int socket, MessageType type, const void *payload, uint32_t payload_bytes,
                  const int *fds, size_t fd_count, std::string &error)
{
    if (payload_bytes > kMaxPayloadBytes) {
        error = "carga de " + std::to_string(payload_bytes) + " bytes por encima del maximo";
        return false;
    }
    if (fd_count > kMaxFds) {
        error = "demasiados descriptores en un mensaje";
        return false;
    }

    MessageHeader header{};
    header.magic = kControlMagic;
    header.type = static_cast<uint16_t>(type);
    header.version = kProtocolVersion;
    header.payload_bytes = payload_bytes;

    iovec parts[2];
    parts[0].iov_base = &header;
    parts[0].iov_len = sizeof(header);
    parts[1].iov_base = const_cast<void *>(payload);
    parts[1].iov_len = payload_bytes;

    msghdr message{};
    message.msg_iov = parts;
    message.msg_iovlen = payload_bytes > 0 ? 2 : 1;

    // El buffer auxiliar tiene que existir mientras dure el sendmsg, de ahi que
    // se declare aqui aunque no haya descriptores que enviar.
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * kMaxFds)]{};
    if (fd_count > 0) {
        message.msg_control = control;
        message.msg_controllen = CMSG_SPACE(sizeof(int) * fd_count);
        cmsghdr *header_control = CMSG_FIRSTHDR(&message);
        header_control->cmsg_level = SOL_SOCKET;
        header_control->cmsg_type = SCM_RIGHTS;
        header_control->cmsg_len = CMSG_LEN(sizeof(int) * fd_count);
        std::memcpy(CMSG_DATA(header_control), fds, sizeof(int) * fd_count);
    }

    ssize_t sent = 0;
    do {
        sent = ::sendmsg(socket, &message, MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);

    if (sent < 0) {
        error = errno_text("sendmsg");
        return false;
    }
    return true;
}

ReceiveResult receive_message(int socket, ReceivedMessage &message, std::string &error)
{
    MessageHeader header{};
    iovec parts[2];
    parts[0].iov_base = &header;
    parts[0].iov_len = sizeof(header);
    parts[1].iov_base = message.payload.data();
    parts[1].iov_len = message.payload.size();

    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * kMaxFds)]{};
    msghdr received{};
    received.msg_iov = parts;
    received.msg_iovlen = 2;
    received.msg_control = control;
    received.msg_controllen = sizeof(control);

    ssize_t bytes = 0;
    do {
        bytes = ::recvmsg(socket, &received, MSG_CMSG_CLOEXEC);
    } while (bytes < 0 && errno == EINTR);

    if (bytes == 0) {
        return ReceiveResult::PeerClosed;
    }
    if (bytes < 0) {
        error = errno_text("recvmsg");
        return ReceiveResult::Failed;
    }

    // Recoger los descriptores antes de cualquier salida por error: si se
    // descartan sin cerrarlos, se filtran en este proceso.
    message.fd_count = 0;
    for (cmsghdr *entry = CMSG_FIRSTHDR(&received); entry != nullptr;
         entry = CMSG_NXTHDR(&received, entry)) {
        if (entry->cmsg_level != SOL_SOCKET || entry->cmsg_type != SCM_RIGHTS) {
            continue;
        }
        const size_t count = (entry->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0; i < count && message.fd_count < kMaxFds; ++i) {
            int fd = -1;
            std::memcpy(&fd, CMSG_DATA(entry) + i * sizeof(int), sizeof(fd));
            message.fds[message.fd_count++] = fd;
        }
    }

    if ((received.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0) {
        error = "mensaje de control truncado";
        message.close_fds();
        return ReceiveResult::Failed;
    }
    if (static_cast<size_t>(bytes) < sizeof(header)) {
        error = "mensaje mas corto que su cabecera";
        message.close_fds();
        return ReceiveResult::Failed;
    }
    if (header.magic != kControlMagic) {
        error = "magia de control incorrecta";
        message.close_fds();
        return ReceiveResult::Failed;
    }
    if (header.version != kProtocolVersion) {
        error = "version de protocolo " + std::to_string(header.version) + ", se esperaba " +
                std::to_string(kProtocolVersion);
        message.close_fds();
        return ReceiveResult::Failed;
    }
    // La longitud declarada tiene que coincidir con lo que realmente llego.
    // Fiarse de la declarada seria dejar que el otro extremo eligiera cuanto
    // leemos de nuestro propio buffer.
    if (header.payload_bytes > kMaxPayloadBytes ||
        header.payload_bytes != static_cast<uint32_t>(bytes) - sizeof(header)) {
        error = "longitud de carga incoherente";
        message.close_fds();
        return ReceiveResult::Failed;
    }

    message.type = static_cast<MessageType>(header.type);
    message.payload_bytes = header.payload_bytes;
    return ReceiveResult::Ok;
}

bool send_error(int socket, int32_t code, const std::string &text)
{
    ErrorPayload payload{};
    payload.code = code;
    const size_t length = std::min(text.size(), sizeof(payload.message) - 1);
    std::memcpy(payload.message, text.data(), length);
    payload.message[length] = '\0';

    std::string ignored;
    return send_message(socket, MessageType::Error, &payload, sizeof(payload), nullptr, 0, ignored);
}

int listen_on(const std::string &path, mode_t mode, std::string &error)
{
    sockaddr_un address{};
    if (!fill_address(path, address, error)) {
        return -1;
    }

    const int socket = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (socket < 0) {
        error = errno_text("socket");
        return -1;
    }

    // Un socket huerfano de una ejecucion anterior impediria enlazar. Solo se
    // borra si nadie escucha en el, cosa que comprueba el connect de prueba.
    if (::unlink(path.c_str()) != 0 && errno != ENOENT) {
        error = errno_text("unlink del socket previo");
        ::close(socket);
        return -1;
    }

    // umask restrictivo durante el bind: el modo definitivo se aplica despues,
    // pero entre bind y chmod el socket no debe quedar abierto a todo el mundo.
    const mode_t previous = ::umask(0777);
    const int bound = ::bind(socket, reinterpret_cast<sockaddr *>(&address), sizeof(address));
    ::umask(previous);
    if (bound != 0) {
        error = errno_text("bind");
        ::close(socket);
        return -1;
    }
    if (::chmod(path.c_str(), mode) != 0) {
        error = errno_text("chmod del socket");
        ::close(socket);
        ::unlink(path.c_str());
        return -1;
    }
    if (::listen(socket, 8) != 0) {
        error = errno_text("listen");
        ::close(socket);
        ::unlink(path.c_str());
        return -1;
    }
    return socket;
}

int connect_to(const std::string &path, std::string &error)
{
    sockaddr_un address{};
    if (!fill_address(path, address, error)) {
        return -1;
    }
    const int socket = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (socket < 0) {
        error = errno_text("socket");
        return -1;
    }
    if (::connect(socket, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
        error = errno_text("connect a " + path);
        ::close(socket);
        return -1;
    }
    return socket;
}

} // namespace p5hrt::ipc
