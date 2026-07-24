#include "p5hrt/client.hpp"

#include "p5hrt/clock.hpp"
#include "p5hrt/ipc/protocol.hpp"

#include <unistd.h>

#include <algorithm>
#include <cstring>

namespace p5hrt {

Client::~Client()
{
    close();
}

void Client::close()
{
    if (socket_ >= 0) {
        // Aviso ordenado al daemon, si el socket sigue vivo. Si ya se cayo, no
        // pasa nada: el daemon detecta el cierre igualmente.
        std::string ignored;
        ipc::send_message(socket_, ipc::MessageType::Close, nullptr, 0, nullptr, 0, ignored);
        ::close(socket_);
        socket_ = -1;
    }
    session_open_ = false;
}

bool Client::connect(const std::string &socket_path, std::string &error)
{
    socket_ = ipc::connect_to(socket_path, error);
    if (socket_ < 0) {
        return false;
    }

    ipc::HelloPayload hello{};
    hello.protocol_version = ipc::kProtocolVersion;
    hello.pid = static_cast<uint32_t>(::getpid());
    if (!ipc::send_message(socket_, ipc::MessageType::Hello, &hello, sizeof(hello), nullptr, 0,
                           error)) {
        return false;
    }

    ipc::ReceivedMessage message;
    if (ipc::receive_message(socket_, message, error) != ipc::ReceiveResult::Ok) {
        error = "el daemon no respondio al saludo: " + error;
        return false;
    }
    if (message.type == ipc::MessageType::Error) {
        const auto *payload = message.as<ipc::ErrorPayload>();
        error = payload != nullptr ? payload->message : "error sin detalle del daemon";
        message.close_fds();
        return false;
    }
    const auto *ack = message.as<ipc::HelloAckPayload>();
    if (ack == nullptr) {
        message.close_fds();
        error = "HelloAck malformado";
        return false;
    }
    model_.name = ack->model.name;
    model_.input_bytes_per_frame = ack->model.input_bytes_per_frame;
    model_.output_bytes_per_frame = ack->model.output_bytes_per_frame;
    model_.max_slots = ack->model.max_slots;
    model_.max_in_flight = ack->model.max_in_flight;
    model_.input_qp_scale = ack->model.input_qp_scale;
    model_.input_qp_zp = ack->model.input_qp_zp;
    model_.input_limvals_min = ack->model.input_limvals_min;
    model_.input_limvals_max = ack->model.input_limvals_max;
    message.close_fds();
    return true;
}

bool Client::open_session(uint32_t requested_slots, uint32_t requested_in_flight,
                          std::string &error, const std::string &model, uint8_t priority)
{
    ipc::OpenSessionPayload request{};
    request.requested_slots = requested_slots;
    request.requested_in_flight = requested_in_flight;
    request.priority = priority;
    const size_t len = std::min(model.size(), sizeof(request.model) - 1);
    std::memcpy(request.model, model.data(), len);
    request.model[len] = '\0';
    if (!ipc::send_message(socket_, ipc::MessageType::OpenSession, &request, sizeof(request),
                           nullptr, 0, error)) {
        return false;
    }

    ipc::ReceivedMessage message;
    if (ipc::receive_message(socket_, message, error) != ipc::ReceiveResult::Ok) {
        return false;
    }
    if (message.type == ipc::MessageType::Error) {
        const auto *payload = message.as<ipc::ErrorPayload>();
        error = payload != nullptr ? payload->message : "el daemon rechazo la sesion";
        message.close_fds();
        return false;
    }
    const auto *ready = message.as<ipc::SessionReadyPayload>();
    if (ready == nullptr || message.fd_count != 3) {
        message.close_fds();
        error = "SessionReady incompleto: faltan descriptores";
        return false;
    }

    // Mapear el segmento validando su cabecera contra el tamano que declara.
    segment_ = ipc::SharedSegment::attach(message.fds[0], ready->layout.total_bytes, error);
    if (!segment_.valid()) {
        // attach cerro nada; cerramos los notifiers que si adoptamos abajo no
        // llegaron a adoptarse.
        ::close(message.fds[1]);
        ::close(message.fds[2]);
        return false;
    }
    if (!view_.attach(segment_.data(), segment_.size(), error)) {
        ::close(message.fds[1]);
        ::close(message.fds[2]);
        return false;
    }
    submit_notifier_ = ipc::Notifier::adopt(message.fds[1]);
    complete_notifier_ = ipc::Notifier::adopt(message.fds[2]);

    granted_slots_ = ready->granted_slots;
    granted_in_flight_ = ready->granted_in_flight;
    // La forma de los tensores es la que el daemon publico en el saludo, pero
    // la refrescamos de la disposicion recibida por si acaso.
    model_.input_bytes_per_frame = ready->layout.input_bytes_per_slot;
    model_.output_bytes_per_frame = ready->layout.output_bytes_per_slot;
    model_.input_qp_scale = ready->input_qp_scale;
    model_.input_qp_zp = ready->input_qp_zp;
    model_.input_limvals_min = ready->input_limvals_min;
    model_.input_limvals_max = ready->input_limvals_max;
    session_open_ = true;
    return true;
}

uint8_t *Client::input_buffer(uint32_t slot)
{
    return view_.input(slot);
}

const uint8_t *Client::output_buffer(uint32_t slot) const
{
    return const_cast<ipc::SessionView &>(view_).output(slot);
}

bool Client::submit(uint32_t slot, uint32_t sequence, uint64_t enqueue_ns)
{
    ipc::SubmitEntry entry{};
    entry.slot = slot;
    entry.sequence = sequence;
    entry.enqueue_ns = enqueue_ns;
    return view_.submit_ring().push(entry);
}

void Client::notify_daemon()
{
    if (view_.submit_ring().should_wake_consumer()) {
        submit_notifier_.signal();
    }
}

bool Client::try_receive(Completion &completion)
{
    ipc::CompleteEntry entry{};
    if (!view_.complete_ring().pop(entry)) {
        return false;
    }
    completion.slot = entry.slot;
    completion.sequence = entry.sequence;
    completion.status = entry.status;
    completion.enqueue_ns = entry.enqueue_ns;
    completion.submit_ns = entry.submit_ns;
    completion.complete_ns = entry.complete_ns;
    return true;
}

namespace {
// Pista de espera activa: en ARM64, la instruccion yield cede recursos del
// procesador (SMT/energia) sin ceder el nucleo, ideal para un spin corto.
inline void cpu_relax()
{
#if defined(__aarch64__)
    asm volatile("yield" ::: "memory");
#else
    // Sin equivalente portable; el bucle de sondeo basta.
#endif
}
} // namespace

bool Client::wait_completion(Completion &completion, int timeout_ms, uint32_t spin_us)
{
    if (try_receive(completion)) {
        return true;
    }
    // Spin adaptativo: sondear el anillo durante la ventana en que se espera la
    // finalizacion. Caza el resultado sin el coste de despertar del eventfd.
    if (spin_us > 0) {
        const uint64_t deadline = monotonic_ns() + static_cast<uint64_t>(spin_us) * 1000ULL;
        while (monotonic_ns() < deadline) {
            if (try_receive(completion)) {
                return true;
            }
            cpu_relax();
        }
    }
    ipc::CompleteRing &ring = view_.complete_ring();
    // Plazo absoluto: los despertares espurios se reintentan hasta agotarlo, sin
    // confundirse con un timeout. El eventfd puede acumular una cuenta obsoleta
    // -una finalizacion cazada por el spin/try_receive no lo drena, pero el daemon
    // sí lo pudo señalar en la carrera del anuncio-, y esa cuenta provoca un
    // despertar inmediato sin dato. Devolver false ahí haría creer al que llama
    // que el daemon no responde cuando está perfectamente vivo.
    const uint64_t deadline_ns =
        timeout_ms > 0 ? monotonic_ns() + static_cast<uint64_t>(timeout_ms) * 1000000ULL : 0;
    for (;;) {
        // Mismo protocolo StoreLoad que el daemon: anunciar, volver a mirar, y
        // solo entonces dormir. La segunda comprobacion evita perder una
        // finalizacion llegada entre el sondeo y el anuncio.
        ring.announce_waiting();
        if (try_receive(completion)) {
            ring.cancel_waiting();
            return true;
        }
        int remaining_ms = timeout_ms;
        if (deadline_ns != 0) {
            const uint64_t now = monotonic_ns();
            if (now >= deadline_ns) {
                ring.cancel_waiting();
                return false; // timeout real
            }
            remaining_ms = static_cast<int>((deadline_ns - now) / 1000000ULL);
            if (remaining_ms <= 0) {
                remaining_ms = 1;
            }
        }
        complete_notifier_.wait(remaining_ms); // despertar real o espurio
        ring.cancel_waiting();
        if (try_receive(completion)) {
            return true;
        }
        // Nada aún: fue un despertar espurio o una cuenta obsoleta; reintentar
        // hasta el plazo. Como eventfd drena toda la cuenta de golpe, a lo sumo
        // una iteracion espuria antes de volver a bloquear de verdad.
    }
}

std::optional<Client::Metrics> Client::query_metrics(std::string &error)
{
    if (!ipc::send_message(socket_, ipc::MessageType::Metrics, nullptr, 0, nullptr, 0, error)) {
        return std::nullopt;
    }
    ipc::ReceivedMessage message;
    if (ipc::receive_message(socket_, message, error) != ipc::ReceiveResult::Ok) {
        return std::nullopt;
    }
    const auto *reply = message.as<ipc::MetricsReplyPayload>();
    if (reply == nullptr) {
        message.close_fds();
        error = "MetricsReply malformado";
        return std::nullopt;
    }
    Metrics metrics;
    metrics.frames_submitted = reply->frames_submitted;
    metrics.frames_completed = reply->frames_completed;
    metrics.frames_failed = reply->frames_failed;
    metrics.submit_overflow = reply->submit_overflow;
    metrics.complete_overflow = reply->complete_overflow;
    metrics.uptime_ns = reply->uptime_ns;
    metrics.busy_ns = reply->busy_ns;
    metrics.in_flight_now = reply->in_flight_now;
    metrics.submit_queue_depth = reply->submit_queue_depth;
    metrics.clients_connected = reply->clients_connected;
    metrics.sessions_open = reply->sessions_open;
    metrics.rss_kb = reply->rss_kb;
    metrics.total_p50_ns = reply->total_p50_ns;
    metrics.total_p90_ns = reply->total_p90_ns;
    metrics.total_p99_ns = reply->total_p99_ns;
    metrics.total_max_ns = reply->total_max_ns;
    metrics.inference_p50_ns = reply->inference_p50_ns;
    metrics.inference_p99_ns = reply->inference_p99_ns;
    message.close_fds();
    return metrics;
}

std::optional<std::vector<Client::Trace>> Client::query_traces(std::string &error)
{
    if (!ipc::send_message(socket_, ipc::MessageType::TraceQuery, nullptr, 0, nullptr, 0, error)) {
        return std::nullopt;
    }
    ipc::ReceivedMessage message;
    if (ipc::receive_message(socket_, message, error) != ipc::ReceiveResult::Ok) {
        return std::nullopt;
    }
    const auto *reply = message.as<ipc::TraceReplyPayload>();
    if (reply == nullptr) {
        message.close_fds();
        error = "TraceReply malformado";
        return std::nullopt;
    }
    std::vector<Trace> traces;
    const uint32_t count = reply->count < 48 ? reply->count : 48;
    for (uint32_t i = 0; i < count; ++i) {
        Trace t;
        t.request_id = reply->traces[i].request_id;
        t.client_id = reply->traces[i].client_id;
        t.model_id = reply->traces[i].model_id;
        t.priority = reply->traces[i].priority;
        t.status = reply->traces[i].status;
        t.queue_ns = reply->traces[i].queue_ns;
        t.inference_ns = reply->traces[i].inference_ns;
        t.total_ns = reply->traces[i].total_ns;
        traces.push_back(t);
    }
    message.close_fds();
    return traces;
}

} // namespace p5hrt
