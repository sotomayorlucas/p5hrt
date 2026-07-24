#pragma once

#include "p5hrt/ipc/layout.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

// Plano de control entre p5hrtd y sus clientes.
//
// Estructuras planas de tamano fijo sobre un socket Unix SOCK_SEQPACKET. Sin
// protobuf, sin JSON, sin longitudes variables que reensamblar: SOCK_SEQPACKET
// conserva los limites de mensaje, asi que cada recvmsg devuelve exactamente un
// mensaje con sus descriptores.
//
// Por aqui no pasa ningun tensor. Solo se negocia la sesion y se entregan los
// descriptores del segmento compartido y de los despertadores.
namespace p5hrt::ipc {

// "P5CT" en little endian.
inline constexpr uint32_t kControlMagic = 0x54433550U;
inline constexpr uint16_t kProtocolVersion = 1;
inline constexpr uint32_t kMaxPayloadBytes = 4096;
inline constexpr size_t kMaxFds = 4;

enum class MessageType : uint16_t {
    Hello = 1,
    HelloAck = 2,
    OpenSession = 3,
    SessionReady = 4,
    Metrics = 5,
    MetricsReply = 6,
    Close = 7,
    Error = 8,
    TraceQuery = 9,   // pedir las trazas recientes
    TraceReply = 10,  // respuesta con las trazas
};

struct MessageHeader {
    uint32_t magic;
    uint16_t type;
    uint16_t version;
    uint32_t payload_bytes;
    uint32_t reserved;
};
static_assert(sizeof(MessageHeader) == 16, "la cabecera de control debe ir sin relleno");

struct HelloPayload {
    uint32_t protocol_version;
    uint32_t pid;
};

struct ModelDescription {
    char name[96];
    char hef_path[256];
    uint64_t input_bytes_per_frame;
    uint64_t output_bytes_per_frame;
    uint32_t input_count;
    uint32_t output_count;
    uint32_t max_slots;
    uint32_t max_in_flight;
    // Cuantización de la entrada, para que el cliente convierta su tensor real a
    // los uint8 del modelo sin tener que abrir el HEF.
    float input_qp_scale;
    float input_qp_zp;
    float input_limvals_min;
    float input_limvals_max;
};

struct HelloAckPayload {
    uint32_t protocol_version;
    uint32_t reserved;
    ModelDescription model;
};

struct OpenSessionPayload {
    uint32_t requested_slots;
    uint32_t requested_in_flight;
    // Modelo a usar, por su id de manifiesto. Vacio: el daemon elige el unico
    // modelo cargado (compatibilidad con el daemon de un modelo de MVP 1).
    char model[96];
    uint8_t priority; // prioridad por defecto de las solicitudes de esta sesion
};

// Acompanado de tres descriptores, en este orden:
//   0: segmento de memoria compartida
//   1: despertador cliente -> daemon (hay envios)
//   2: despertador daemon -> cliente (hay finalizaciones)
struct SessionReadyPayload {
    SegmentLayout layout;
    uint32_t granted_slots;
    uint32_t granted_in_flight;
    // Cuantización de la entrada del modelo ya cargado. Va aquí, y no solo en el
    // HelloAck, porque el modelo se carga al abrir la sesión: es el primer
    // momento en que estos valores son reales.
    float input_qp_scale;
    float input_qp_zp;
    float input_limvals_min;
    float input_limvals_max;
};

struct MetricsReplyPayload {
    uint64_t frames_submitted;
    uint64_t frames_completed;
    uint64_t frames_failed;
    uint64_t submit_overflow;
    uint64_t complete_overflow;
    uint64_t uptime_ns;
    uint64_t busy_ns;
    uint32_t in_flight_now;
    uint32_t submit_queue_depth;
    uint32_t clients_connected;
    uint32_t sessions_open;
    // Añadidos para la observabilidad (p5hrt-top / p5hrt-web): percentiles de
    // latencia de los histogramas del daemon y su propio RSS. Fuera del camino
    // crítico; se rellenan al responder una consulta, no por trama.
    uint64_t rss_kb;           // RSS del daemon, autoleído de /proc/self
    uint64_t total_p50_ns;     // captura -> fin (extremo a extremo del daemon)
    uint64_t total_p90_ns;
    uint64_t total_p99_ns;
    uint64_t total_max_ns;
    uint64_t inference_p50_ns; // lanzada -> fin (NPU)
    uint64_t inference_p99_ns;
};

struct ErrorPayload {
    int32_t code;
    char message[252];
};

// Traza de una solicitud tal como viaja al inspector: sus etapas ya calculadas,
// para seguir una muestra de la captura al resultado.
struct WireTrace {
    uint64_t request_id;
    uint32_t client_id;
    uint32_t model_id;
    uint32_t priority;
    int32_t status;
    uint64_t queue_ns;     // llegada -> planificada
    uint64_t inference_ns; // lanzada -> fin
    uint64_t total_ns;     // captura -> fin
};

struct TraceReplyPayload {
    uint32_t count;
    uint32_t reserved;
    WireTrace traces[48]; // las más recientes; 48 * 44 < 4096
};

struct ReceivedMessage {
    MessageType type = MessageType::Error;
    uint32_t payload_bytes = 0;
    std::array<uint8_t, kMaxPayloadBytes> payload{};
    std::array<int, kMaxFds> fds{};
    size_t fd_count = 0;

    // Interpreta la carga como T, comprobando el tamano. Devuelve nullptr si no
    // encaja: un mensaje malformado no debe convertirse en una lectura fuera de
    // rango.
    template <typename T>
    const T *as() const
    {
        if (payload_bytes != sizeof(T)) {
            return nullptr;
        }
        return reinterpret_cast<const T *>(payload.data());
    }

    void close_fds();
};

enum class ReceiveResult { Ok, PeerClosed, Failed };

bool send_message(int socket, MessageType type, const void *payload, uint32_t payload_bytes,
                  const int *fds, size_t fd_count, std::string &error);

ReceiveResult receive_message(int socket, ReceivedMessage &message, std::string &error);

bool send_error(int socket, int32_t code, const std::string &message);

// Crea el socket de escucha del daemon. Borra un socket huerfano previo si lo
// hay, y aplica el modo indicado antes de aceptar conexiones.
int listen_on(const std::string &path, mode_t mode, std::string &error);

// Lado cliente. Devuelve -1 y rellena `error` si no se pudo conectar.
int connect_to(const std::string &path, std::string &error);

const char *message_type_name(MessageType type);

} // namespace p5hrt::ipc
