#include <algorithm>
#include "mm_server.hpp"

#include "p5hrt/clock.hpp"
#include "p5hrt/ipc/protocol.hpp"
#include "p5hrt/ipc/ring.hpp"

#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>

#include <chrono>
#include <cstring>
#include <vector>

namespace p5hrt::mm {

namespace {

// RSS del propio daemon, en kB, de /proc/self/status. Solo se llama al responder
// una consulta de métricas (2-4 Hz), no en el camino crítico.
uint64_t self_rss_kb()
{
    std::FILE *f = std::fopen("/proc/self/status", "re");
    if (f == nullptr) {
        return 0;
    }
    char line[256];
    uint64_t kb = 0;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::sscanf(line, "VmRSS: %llu kB", reinterpret_cast<unsigned long long *>(&kb)) == 1) {
            break;
        }
    }
    std::fclose(f);
    return kb;
}

void log_line(const std::string &message)
{
    const std::string line = "p5hrtd: " + message + "\n";
    [[maybe_unused]] ssize_t n = ::write(STDERR_FILENO, line.data(), line.size());
}

uint32_t round_up_pow2(uint32_t value)
{
    uint32_t result = 1;
    while (result < value) {
        result <<= 1;
    }
    return result;
}

} // namespace

Server::Server(ServerOptions options) : options_(std::move(options)) {}

uint32_t Server::allocate_session_id()
{
    std::lock_guard<std::mutex> lock(id_mutex_);
    if (!free_ids_.empty()) {
        const uint32_t id = free_ids_.back();
        free_ids_.pop_back();
        return id;
    }
    return next_new_id_++;
}

void Server::release_session_id(uint32_t id)
{
    std::lock_guard<std::mutex> lock(id_mutex_);
    free_ids_.push_back(id);
}

Server::~Server()
{
    if (dispatcher_.joinable()) {
        dispatcher_.join();
    }
    sessions_.clear();
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
    }
    if (wake_fd_ >= 0) {
        ::close(wake_fd_);
    }
    if (dispatch_wake_ >= 0) {
        ::close(dispatch_wake_);
    }
    ::unlink(options_.socket_path.c_str());
}

void Server::request_stop()
{
    stop_.store(true, std::memory_order_release);
    const uint64_t one = 1;
    if (wake_fd_ >= 0) {
        [[maybe_unused]] ssize_t n = ::write(wake_fd_, &one, sizeof(one));
    }
    if (dispatch_wake_ >= 0) {
        [[maybe_unused]] ssize_t n = ::write(dispatch_wake_, &one, sizeof(one));
    }
    // Desbloquear a los hilos de cliente parados en recvmsg.
    std::lock_guard<std::mutex> lock(clients_mutex_);
    for (int fd : client_sockets_) {
        ::shutdown(fd, SHUT_RDWR);
    }
}

bool Server::open_session(int socket, const ipc::ReceivedMessage &message, std::string &error,
                          uint32_t *out_id)
{
    const auto *request = message.as<ipc::OpenSessionPayload>();
    if (request == nullptr) {
        ipc::send_error(socket, EINVAL, "OpenSession con carga incorrecta");
        error = "OpenSession malformado";
        return false;
    }

    // Elegir modelo: por nombre, o el unico cargado si el nombre viene vacio.
    std::string model_name(request->model, ::strnlen(request->model, sizeof(request->model)));
    if (model_name.empty()) {
        const std::vector<std::string> ids = registry_.ids();
        if (ids.size() == 1) {
            model_name = ids[0];
        } else {
            ipc::send_error(socket, EINVAL, "hay varios modelos; especifica cual");
            error = "sin modelo y hay " + std::to_string(ids.size());
            return false;
        }
    }
    const models::Manifest *manifest = registry_.find(model_name);
    if (manifest == nullptr) {
        ipc::send_error(socket, ENOENT, "modelo desconocido: " + model_name);
        error = "modelo desconocido: " + model_name;
        return false;
    }
    if (manifest->input_bytes == 0 || manifest->output_bytes == 0) {
        ipc::send_error(socket, EINVAL, "el manifiesto no declara input_bytes/output_bytes");
        error = "manifiesto de " + model_name + " sin tamanos de tensor";
        return false;
    }
    std::string verify_error;
    if (!models::verify_hef(*manifest, registry_.manifest_path(model_name), verify_error)) {
        ipc::send_error(socket, EIO, verify_error);
        error = verify_error;
        return false;
    }

    auto session = std::make_unique<MmSession>();
    session->id = allocate_session_id();
    // Si open_session falla antes de registrar la sesion, el id vuelve al pool.
    bool session_committed = false;
    struct IdReleaser {
        Server *server;
        uint32_t id;
        const bool *committed;
        ~IdReleaser()
        {
            if (!*committed) {
                server->release_session_id(id);
            }
        }
    } id_releaser{this, session->id, &session_committed};
    session->socket = socket;
    session->model_name = model_name;
    session->priority = request->priority == 0 ? manifest->default_priority : request->priority;

    // Varios trabajos en vuelo por sesion: cada solicitud lleva su slot como
    // token, y la binding de ese slot apunta a la arena del cliente. Se concede
    // lo que pida, acotado; la profundidad util es 3-5 (MVP 0).
    constexpr uint32_t kMaxInFlight = 8;
    session->granted_in_flight =
        request->requested_in_flight == 0 ? 1
        : (request->requested_in_flight > kMaxInFlight ? kMaxInFlight
                                                       : request->requested_in_flight);
    session->granted_slots = session->granted_in_flight + 1; // un hueco de margen
    const uint32_t ring_capacity = round_up_pow2(session->granted_slots * 2);

    ipc::SegmentLayout layout{};
    if (!ipc::compute_layout(session->granted_slots, ring_capacity, manifest->input_bytes,
                             manifest->output_bytes, layout)) {
        error = "no se pudo calcular la disposicion";
        return false;
    }
    session->segment = ipc::SharedSegment::create(layout.total_bytes, "p5hrt-mm", error);
    if (!session->segment.valid() ||
        !session->view.initialize(session->segment.data(), session->segment.size(), layout,
                                  error)) {
        return false;
    }
    session->submit_notifier = ipc::Notifier::create(error);
    session->complete_notifier = ipc::Notifier::create(error);
    if (!session->submit_notifier.valid() || !session->complete_notifier.valid()) {
        return false;
    }

    session->arenas.input_base = session->view.input(0);
    session->arenas.input_stride = session->view.input_stride();
    session->arenas.input_arena_bytes = session->view.input_arena_bytes();
    session->arenas.output_base = session->view.output(0);
    session->arenas.output_stride = session->view.output_stride();
    session->arenas.output_arena_bytes = session->view.output_arena_bytes();

    SessionOptions model_options;
    model_options.hef_path = models::resolve_hef_path(*manifest, registry_.manifest_path(model_name))
                                 .string();
    model_options.slots = session->granted_slots;
    model_options.dma_map = true;
    model_options.external = &session->arenas;
    model_options.use_scheduler = true;   // multiples modelos en la VDevice compartida
    model_options.vdevice_group_id = group_id_;
    // Prioridad/threshold del scheduler de HailoRT. La prioridad es POR-SESION:
    // la base del manifiesto (por-modelo, que protege al clasificador del batching
    // de la FFT de fondo) AJUSTADA por la prioridad que pide el cliente, para que
    // un cliente latency-critico gane turno frente a otro glotón del MISMO modelo
    // -que la prioridad por-modelo no diferencia (fairness por cliente)-. Cada
    // sesion tiene su propio ConfiguredInferModel, asi que HailoRT puede darles
    // prioridades distintas aunque compartan el HEF.
    const int hp = static_cast<int>(manifest->scheduler_priority) +
                   (static_cast<int>(session->priority) -
                    static_cast<int>(manifest->default_priority));
    model_options.scheduler_priority = static_cast<uint8_t>(std::clamp(hp, 0, 31));
    model_options.scheduler_threshold = manifest->scheduler_threshold;
    model_options.scheduler_timeout_ms = manifest->scheduler_timeout_ms;
    {
        // Serializado: HailoRT no admite configurar dos modelos a la vez sobre
        // la VDevice compartida.
        std::lock_guard<std::mutex> device_lock(device_mutex_);
        session->model = HefSession::create(model_options, error);
    }
    if (!session->model) {
        ipc::send_error(socket, EIO, "no se pudo cargar el modelo: " + error);
        return false;
    }
    if (session->model->inputs().size() != 1 || session->model->outputs().size() != 1) {
        error = "MVP 3 (primera version) solo admite modelos de una entrada y una salida";
        ipc::send_error(socket, EINVAL, error);
        return false;
    }

    session->backend = std::make_unique<HailoBackend>(session->id, std::move(session->model));
    session->backend->set_completion_fd(dispatch_wake_);

    // Registrar en el Engine y en el mapa, bajo el cerrojo compartido con el
    // despacho.
    const EdgeInfo &in = session->backend->session().inputs()[0];
    ipc::SessionReadyPayload ready{};
    ready.layout = session->view.layout();
    ready.granted_slots = session->granted_slots;
    ready.granted_in_flight = session->granted_in_flight;
    ready.input_qp_scale = in.qp_scale;
    ready.input_qp_zp = in.qp_zp;
    ready.input_limvals_min = in.limvals_min;
    ready.input_limvals_max = in.limvals_max;
    int fds[3] = {session->segment.fd(), session->submit_notifier.fd(),
                  session->complete_notifier.fd()};

    const uint32_t id = session->id;
    const uint32_t priority = session->priority; // antes de mover la sesión
    {
        std::lock_guard<std::mutex> lock(mutex_);
        engine_->add_backend(session->backend.get());
        // Fairness/proteccion por cliente: un cliente de prioridad BAJA (por debajo
        // del default del modelo) queda capado a 1 trabajo en vuelo, para no inundar
        // la cola del NPU por delante de un cliente latency-critico del MISMO modelo
        // (la prioridad de HailoRT no separa fuerte a dos sesiones del mismo HEF).
        // Los de prioridad normal/alta conservan su in-flight concedido.
        const uint32_t quota = priority < manifest->default_priority
                                   ? std::min<uint32_t>(session->granted_in_flight, 1U)
                                   : session->granted_in_flight;
        engine_->set_client_quota(id, quota);
        sessions_[id] = std::move(session);
        session_committed = true; // ya registrada: el id se libera al retirarla
    }

    if (!ipc::send_message(socket, ipc::MessageType::SessionReady, &ready, sizeof(ready), fds, 3,
                           error)) {
        close_session(id);
        return false;
    }
    if (out_id != nullptr) {
        *out_id = id;
    }
    log_line("sesion " + std::to_string(id) + " abierta para el modelo " + model_name +
             " (prioridad " + std::to_string(priority) + ")");
    return true;
}

void Server::close_session(uint32_t id)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(id);
    if (it == sessions_.end()) {
        return;
    }
    // Marcar para cierre; el despacho la retira cuando no le quede nada en
    // vuelo, y entonces se destruye (deshaciendo DMA antes de soltar el
    // segmento).
    it->second->closing = true;
}

void Server::reply_metrics(int socket)
{
    ipc::MetricsReplyPayload reply{};
    std::string ignored;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        reply.clients_connected = static_cast<uint32_t>(sessions_.size());
        reply.sessions_open = static_cast<uint32_t>(sessions_.size());
        const MetricsEntry all = engine_->metrics().aggregate();
        reply.frames_submitted = all.submitted;
        reply.frames_completed = all.completed;
        reply.frames_failed = all.failed;
        reply.submit_overflow = all.rejected;
        reply.in_flight_now = engine_->in_flight();      // lanzados, sin terminar
        reply.submit_queue_depth = engine_->pending();   // en cola, esperando turno
        reply.complete_overflow = complete_overflow_;    // finalizaciones caidas
        // Tiempo total de NPU ocupada = suma de las inferencias (media x cuenta),
        // para la ocupación; y el uptime desde que arrancó el servicio.
        reply.busy_ns = static_cast<uint64_t>(all.inference.mean_ns() *
                                              static_cast<double>(all.inference.count()));
        reply.uptime_ns = monotonic_ns() - start_ns_;
        // Percentiles de los histogramas, para los monitores. Fuera del camino
        // crítico: solo se calcula al responder una consulta (a 2-4 Hz).
        reply.total_p50_ns = all.total.percentile_ns(0.50);
        reply.total_p90_ns = all.total.percentile_ns(0.90);
        reply.total_p99_ns = all.total.percentile_ns(0.99);
        reply.total_max_ns = all.total.max_ns();
        reply.inference_p50_ns = all.inference.percentile_ns(0.50);
        reply.inference_p99_ns = all.inference.percentile_ns(0.99);
    }
    reply.rss_kb = self_rss_kb();
    ipc::send_message(socket, ipc::MessageType::MetricsReply, &reply, sizeof(reply), nullptr, 0,
                      ignored);
}

void Server::reply_traces(int socket)
{
    ipc::TraceReplyPayload reply{};
    std::vector<TraceRecord> recent(48);
    size_t n = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        n = engine_->traces().recent(recent.data(), recent.size());
    }
    reply.count = static_cast<uint32_t>(n);
    for (size_t i = 0; i < n; ++i) {
        const TraceRecord &r = recent[i];
        ipc::WireTrace &w = reply.traces[i];
        w.request_id = r.request_id;
        w.client_id = r.client_id;
        w.model_id = r.model_id;
        w.priority = r.priority;
        w.status = r.status;
        w.queue_ns = r.queue_ns();
        w.inference_ns = r.inference_ns();
        w.total_ns = r.total_ns();
    }
    std::string ignored;
    ipc::send_message(socket, ipc::MessageType::TraceReply, &reply, sizeof(reply), nullptr, 0,
                      ignored);
}

void Server::serve_client(int socket)
{
    uint32_t my_session = 0;
    bool closing = false;
    while (!closing && !stop_.load(std::memory_order_acquire)) {
        ipc::ReceivedMessage message;
        std::string error;
        const ipc::ReceiveResult result = ipc::receive_message(socket, message, error);
        if (result == ipc::ReceiveResult::PeerClosed) {
            break;
        }
        if (result == ipc::ReceiveResult::Failed) {
            log_line("mensaje descartado: " + error);
            continue;
        }
        switch (message.type) {
        case ipc::MessageType::Hello: {
            ipc::HelloAckPayload ack{};
            ack.protocol_version = ipc::kProtocolVersion;
            ipc::send_message(socket, ipc::MessageType::HelloAck, &ack, sizeof(ack), nullptr, 0,
                              error);
            break;
        }
        case ipc::MessageType::OpenSession: {
            uint32_t sid = 0;
            if (open_session(socket, message, error, &sid)) {
                my_session = sid;
            } else {
                log_line("open_session fallo: " + error);
            }
            break;
        }
        case ipc::MessageType::Metrics:
            reply_metrics(socket);
            break;
        case ipc::MessageType::TraceQuery:
            reply_traces(socket);
            break;
        case ipc::MessageType::Close:
            closing = true;
            break;
        default:
            ipc::send_error(socket, EINVAL, "mensaje inesperado");
            break;
        }
        message.close_fds();
    }

    if (my_session != 0) {
        log_line("cerrando sesion " + std::to_string(my_session));
        close_session(my_session);
    }
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        for (auto it = client_sockets_.begin(); it != client_sockets_.end(); ++it) {
            if (*it == socket) {
                client_sockets_.erase(it);
                break;
            }
        }
    }
    ::close(socket);
    // El hilo desprendido termina: contabilizarlo y despertar la barrera de
    // apagado si es el ultimo. Bajar la cuenta bajo el cerrojo para que el
    // predicado de espera la vea consistente.
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        if (--active_clients_ == 0) {
            clients_cv_.notify_all();
        }
    }
}

void Server::dispatch_loop()
{
    if (options_.dispatch_affinity_cpu >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(static_cast<size_t>(options_.dispatch_affinity_cpu), &set);
        ::pthread_setaffinity_np(::pthread_self(), sizeof(set), &set);
    }

    // eventfd de despertar: lo escriben los envios de los clientes (via su
    // notifier, que el despacho tambien vigila) y las finalizaciones de los
    // backends. Aqui se drena.
    std::vector<pollfd> fds;

    while (!stop_.load(std::memory_order_acquire)) {
        bool made_progress = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const uint64_t now = monotonic_ns();

            // Drenar los anillos de envio de cada sesion hacia el Engine.
            for (auto &[id, session] : sessions_) {
                if (session->closing) {
                    continue;
                }
                ipc::SubmitEntry entry{};
                while (session->view.submit_ring().pop(entry)) {
                    engine::Submission s;
                    s.request_id = (static_cast<uint64_t>(id) << 32) | entry.sequence;
                    s.client_id = id;
                    s.model_id = id;
                    s.priority = session->priority;
                    s.capture_ns = entry.enqueue_ns;
                    s.enqueue_ns = now;
                    s.token = entry.slot; // slot -y arena- de esta solicitud
                    engine_->submit(s);
                    made_progress = true;
                }
            }

            const engine::Engine::StepResult step = engine_->step(now);
            made_progress = made_progress || step.launched > 0 || step.completed > 0;

            // Retirar sesiones cerradas que ya no tienen nada en vuelo.
            for (auto it = sessions_.begin(); it != sessions_.end();) {
                MmSession &session = *it->second;
                if (session.closing && session.backend->in_flight() == 0) {
                    const uint32_t freed = session.id;
                    engine_->remove_backend(freed);
                    it = sessions_.erase(it);
                    release_session_id(freed); // el id vuelve al pool para reusarse
                } else {
                    ++it;
                }
            }
        }

        // Si hubo trabajo, volver a mirar sin dormir. Si no, anunciar la espera
        // en cada anillo de envio -para que la señal del cliente despierte el
        // poll- y dormir hasta que llegue un envio o una finalización.
        if (made_progress) {
            continue;
        }

        fds.clear();
        fds.push_back({dispatch_wake_, POLLIN, 0});
        {
            std::lock_guard<std::mutex> lock(mutex_);
            bool pending = false;
            for (const auto &[id, session] : sessions_) {
                if (session->closing) {
                    continue;
                }
                session->view.submit_ring().announce_waiting();
                if (!session->view.submit_ring().empty()) {
                    pending = true;
                }
                fds.push_back({session->submit_notifier.fd(), POLLIN, 0});
            }
            if (pending) {
                // Llegó un envío entre el drenaje y el anuncio: no dormir.
                for (const auto &[id, session] : sessions_) {
                    if (!session->closing) {
                        session->view.submit_ring().cancel_waiting();
                    }
                }
                continue;
            }
        }

        ::poll(fds.data(), fds.size(), 100); // plazo de guarda
        for (const pollfd &p : fds) {
            if ((p.revents & POLLIN) != 0) {
                uint64_t value = 0;
                [[maybe_unused]] ssize_t n = ::read(p.fd, &value, sizeof(value));
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto &[id, session] : sessions_) {
                if (!session->closing) {
                    session->view.submit_ring().cancel_waiting();
                }
            }
        }
    }
}

bool Server::run(std::string &error)
{
    start_ns_ = monotonic_ns(); // para el uptime de las métricas
    std::vector<std::string> errors;
    registry_.load_directory(options_.models_dir, errors);
    for (const std::string &e : errors) {
        log_line("registro: " + e);
    }
    if (registry_.size() == 0) {
        error = "no se cargo ningun modelo de " + options_.models_dir;
        return false;
    }
    log_line("modelos cargados: " + std::to_string(registry_.size()));

    engine::Engine::Config cfg;
    cfg.queue_capacity = 256;
    cfg.max_total_in_flight = options_.max_total_in_flight;
    engine_ = std::make_unique<engine::Engine>(cfg);
    engine_->on_result([this](const TraceRecord &r) {
        // Llamado dentro de engine_->step(), con mutex_ ya tomado por el
        // despacho. Enruta el resultado al anillo de finalizacion del cliente.
        const uint32_t sid = static_cast<uint32_t>(r.request_id >> 32);
        auto it = sessions_.find(sid);
        if (it == sessions_.end()) {
            return;
        }
        MmSession &session = *it->second;
        ipc::CompleteEntry ce{};
        ce.slot = r.token; // el slot que el cliente uso para esta solicitud
        ce.sequence = static_cast<uint32_t>(r.request_id & 0xFFFFFFFFULL);
        ce.status = r.status;
        ce.enqueue_ns = r.capture_ns;
        ce.submit_ns = r.submit_ns;
        ce.complete_ns = r.complete_ns;
        if (!session.view.complete_ring().push(ce)) {
            ++complete_overflow_; // el cliente no drena: la finalizacion se cae, se cuenta
        } else if (session.view.complete_ring().should_wake_consumer()) {
            session.complete_notifier.signal();
        }
    });

    listen_fd_ = ipc::listen_on(options_.socket_path, options_.socket_mode, error);
    if (listen_fd_ < 0) {
        return false;
    }
    wake_fd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    dispatch_wake_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake_fd_ < 0 || dispatch_wake_ < 0) {
        error = "eventfd fallo";
        return false;
    }

    dispatcher_ = std::thread([this] { dispatch_loop(); });
    log_line("escuchando en " + options_.socket_path);
    accept_loop();
    log_line("parada solicitada");
    return true;
}

void Server::accept_loop()
{
    while (!stop_.load(std::memory_order_acquire)) {
        pollfd fds[2] = {{listen_fd_, POLLIN, 0}, {wake_fd_, POLLIN, 0}};
        const int ready = ::poll(fds, 2, -1);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if ((fds[1].revents & POLLIN) != 0) {
            break;
        }
        if ((fds[0].revents & POLLIN) == 0) {
            continue;
        }
        const int client = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (client < 0) {
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            client_sockets_.push_back(client);
            ++active_clients_; // se contabiliza antes de desprender el hilo
        }
        // Un hilo de control por cliente, DESPRENDIDO: libera su pila al terminar
        // en vez de acumularse. El despacho es aparte y central.
        std::thread([this, client] { serve_client(client); }).detach();
    }

    // Apagado: cerrar los sockets de cliente para que serve_client salga de
    // recvmsg, y esperar con la barrera a que todos los hilos desprendidos
    // terminen antes de devolver (evita que accedan al Server ya destruido).
    stop_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        for (int fd : client_sockets_) {
            ::shutdown(fd, SHUT_RDWR);
        }
    }
    {
        std::unique_lock<std::mutex> lock(clients_mutex_);
        clients_cv_.wait_for(lock, std::chrono::seconds(5),
                             [this] { return active_clients_ == 0; });
    }
    if (dispatcher_.joinable()) {
        dispatcher_.join();
    }
}

} // namespace p5hrt::mm
