#include "session.hpp"

#include "p5hrt/clock.hpp"
#include "p5hrt/ipc/ring.hpp"

#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace p5hrt::daemon {

namespace {

// Redondea a la potencia de dos mayor o igual. La capacidad del anillo debe
// serlo, y ademas dar hueco para todos los slots.
uint32_t round_up_pow2(uint32_t value)
{
    uint32_t result = 1;
    while (result < value) {
        result <<= 1;
    }
    return result;
}

} // namespace

ClientSession::ClientSession(uint32_t id, int socket) : id_(id), socket_(socket) {}

ClientSession::~ClientSession()
{
    stop();
    // El resto se libera en orden inverso de declaracion: primero el modelo
    // (deshace el DMA), despues el segmento.
}

bool ClientSession::open(const std::string &hef_path, const std::string &device_id,
                         uint32_t requested_slots, uint32_t requested_in_flight, int affinity_cpu,
                         std::string &error)
{
    affinity_cpu_ = affinity_cpu;

    // El barrido de MVP 0 fijo la profundidad util en 3 para el modelo de
    // contexto unico. Se concede lo que pida el cliente, acotado por un maximo
    // razonable, y los slots nunca por debajo de los trabajos en vuelo.
    constexpr uint32_t kMaxInFlight = 16;
    constexpr uint32_t kMaxSlots = 64;
    granted_in_flight_ = std::clamp<uint32_t>(requested_in_flight, 1, kMaxInFlight);
    granted_slots_ = std::clamp<uint32_t>(requested_slots, granted_in_flight_, kMaxSlots);

    // Primero un modelo temporal para conocer las formas de los tensores, sin
    // arenas todavia: necesitamos su tamano para dimensionar el segmento.
    SessionOptions probe_options;
    probe_options.hef_path = hef_path;
    probe_options.device_id = device_id;
    probe_options.slots = 1;
    probe_options.dma_map = false;
    probe_options.prefault = false;
    std::unique_ptr<HefSession> probe = HefSession::create(probe_options, error);
    if (!probe) {
        return false;
    }
    if (probe->inputs().size() != 1 || probe->outputs().size() != 1) {
        error = "MVP 1 solo admite modelos de una entrada y una salida; " + hef_path + " tiene " +
                std::to_string(probe->inputs().size()) + " y " +
                std::to_string(probe->outputs().size());
        return false;
    }
    const uint64_t input_bytes = probe->input_bytes_per_frame();
    const uint64_t output_bytes = probe->output_bytes_per_frame();
    probe.reset(); // suelta el Hailo antes de recrearlo con las arenas

    const uint32_t ring_capacity = round_up_pow2(granted_slots_);

    ipc::SegmentLayout layout{};
    if (!ipc::compute_layout(granted_slots_, ring_capacity, input_bytes, output_bytes, layout)) {
        error = "no se pudo calcular la disposicion del segmento";
        return false;
    }

    segment_ = ipc::SharedSegment::create(layout.total_bytes, "p5hrt-session", error);
    if (!segment_.valid()) {
        return false;
    }
    if (!view_.initialize(segment_.data(), segment_.size(), layout, error)) {
        return false;
    }

    submit_notifier_ = ipc::Notifier::create(error);
    complete_notifier_ = ipc::Notifier::create(error);
    completion_wakeup_ = ipc::Notifier::create(error);
    if (!submit_notifier_.valid() || !complete_notifier_.valid() || !completion_wakeup_.valid()) {
        return false;
    }

    // Ahora el modelo definitivo, con los bindings apuntando a las arenas del
    // segmento. Aqui es donde la NPU queda enganchada a la memoria del cliente.
    arenas_.input_base = view_.input(0);
    arenas_.input_stride = view_.input_stride();
    arenas_.input_arena_bytes = view_.input_arena_bytes();
    arenas_.output_base = view_.output(0);
    arenas_.output_stride = view_.output_stride();
    arenas_.output_arena_bytes = view_.output_arena_bytes();

    SessionOptions options;
    options.hef_path = hef_path;
    options.device_id = device_id;
    options.slots = granted_slots_;
    options.dma_map = true;
    options.external = &arenas_;
    model_ = HefSession::create(options, error);
    if (!model_) {
        return false;
    }

    jobs_ = std::vector<InFlight>(granted_slots_);
    hailo_jobs_ = std::vector<hailort::AsyncInferJob>(granted_slots_);

    started_ns_ = monotonic_ns();
    stop_requested_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    dispatcher_ = std::thread([this] { dispatch_loop(); });
    return true;
}

void ClientSession::fill_session_ready(ipc::SessionReadyPayload &payload, int fds[3]) const
{
    payload.layout = view_.layout();
    payload.granted_slots = granted_slots_;
    payload.granted_in_flight = granted_in_flight_;
    if (model_ && !model_->inputs().empty()) {
        const EdgeInfo &in = model_->inputs()[0];
        payload.input_qp_scale = in.qp_scale;
        payload.input_qp_zp = in.qp_zp;
        payload.input_limvals_min = in.limvals_min;
        payload.input_limvals_max = in.limvals_max;
    }
    fds[0] = segment_.fd();
    fds[1] = submit_notifier_.fd();
    fds[2] = complete_notifier_.fd();
}

void ClientSession::describe_model(ipc::ModelDescription &model) const
{
    std::memset(&model, 0, sizeof(model));
    if (!model_) {
        return;
    }
    const std::string name = model_->inputs().empty() ? "" : model_->inputs()[0].name;
    std::strncpy(model.name, name.c_str(), sizeof(model.name) - 1);
    model.input_bytes_per_frame = model_->input_bytes_per_frame();
    model.output_bytes_per_frame = model_->output_bytes_per_frame();
    model.input_count = static_cast<uint32_t>(model_->inputs().size());
    model.output_count = static_cast<uint32_t>(model_->outputs().size());
    model.max_slots = granted_slots_;
    model.max_in_flight = granted_in_flight_;
    if (!model_->inputs().empty()) {
        const EdgeInfo &in = model_->inputs()[0];
        model.input_qp_scale = in.qp_scale;
        model.input_qp_zp = in.qp_zp;
        model.input_limvals_min = in.limvals_min;
        model.input_limvals_max = in.limvals_max;
    }
}

void ClientSession::collect_metrics(ipc::MetricsReplyPayload &reply) const
{
    reply.frames_submitted = metrics_.submitted.load(std::memory_order_relaxed);
    reply.frames_completed = metrics_.completed.load(std::memory_order_relaxed);
    reply.frames_failed = metrics_.failed.load(std::memory_order_relaxed);
    reply.submit_overflow = view_.submit_ring().overflow_count();
    reply.complete_overflow = view_.complete_ring().overflow_count();
    reply.uptime_ns = started_ns_ > 0 ? monotonic_ns() - started_ns_ : 0;
    reply.busy_ns = metrics_.busy_ns.load(std::memory_order_relaxed);
    reply.in_flight_now = metrics_.in_flight.load(std::memory_order_relaxed);
    reply.submit_queue_depth = view_.valid() ? view_.submit_ring().size() : 0;
}

size_t ClientSession::reap_completed()
{
    // El unico productor del anillo de finalizacion es este hilo. Los callbacks
    // de HailoRT solo marcan done y el instante; aqui se construye la entrada y
    // se empuja, de modo que el anillo sigue siendo SPSC.
    size_t reaped = 0;
    ipc::CompleteRing &ring = view_.complete_ring();
    for (uint32_t slot = 0; slot < granted_slots_; ++slot) {
        InFlight &job = jobs_[slot];
        if (!job.active || !job.done.load(std::memory_order_acquire)) {
            continue;
        }
        const int32_t status = job.status.load(std::memory_order_relaxed);
        const uint64_t complete_ns = job.complete_ns.load(std::memory_order_relaxed);

        ipc::CompleteEntry entry{};
        entry.slot = slot;
        entry.sequence = job.sequence;
        entry.status = status;
        entry.enqueue_ns = job.enqueue_ns;
        entry.submit_ns = job.submit_ns;
        entry.complete_ns = complete_ns;
        while (!ring.push(entry)) {
            // El anillo de finalizacion tiene hueco para todos los slots, asi
            // que no puede llenarse si el cliente respeta su conjunto de slots.
            // Si aun asi ocurre, el cliente va muy retrasado: cedemos y
            // reintentamos en vez de descartar el resultado.
            std::this_thread::yield();
            if (stop_requested_.load(std::memory_order_acquire)) {
                return reaped;
            }
        }

        job.active = false;
        hailo_jobs_[slot] = hailort::AsyncInferJob();
        --in_flight_now_;
        metrics_.in_flight.store(in_flight_now_, std::memory_order_relaxed);
        if (status == static_cast<int32_t>(HAILO_SUCCESS)) {
            metrics_.completed.fetch_add(1, std::memory_order_relaxed);
        } else {
            metrics_.failed.fetch_add(1, std::memory_order_relaxed);
        }
        // Al vaciarse el pipeline se cierra el intervalo de ocupacion abierto en
        // launch_pending. `complete_ns` marca el fin real del ultimo trabajo.
        if (in_flight_now_ == 0 && busy_since_ns_ != 0) {
            metrics_.busy_ns.fetch_add(complete_ns - busy_since_ns_, std::memory_order_relaxed);
            busy_since_ns_ = 0;
        }
        ++reaped;
    }
    if (reaped > 0 && view_.complete_ring().should_wake_consumer()) {
        complete_notifier_.signal();
    }
    return reaped;
}

bool ClientSession::launch_pending()
{
    bool launched_any = false;
    ipc::SubmitRing &ring = view_.submit_ring();
    const auto timeout = std::chrono::milliseconds(5000);

    while (in_flight_now_ < granted_in_flight_) {
        ipc::SubmitEntry entry{};
        if (!ring.pop(entry)) {
            break;
        }
        if (entry.slot >= granted_slots_) {
            // Slot fuera de rango: lo devolvemos como error en vez de tocar
            // memoria invalida. El cliente controla los slots, pero el daemon
            // no se fia de lo que llega por memoria compartida.
            ipc::CompleteEntry bad{};
            bad.slot = entry.slot;
            bad.sequence = entry.sequence;
            bad.status = static_cast<int32_t>(HAILO_INVALID_ARGUMENT);
            bad.enqueue_ns = entry.enqueue_ns;
            bad.submit_ns = monotonic_ns();
            bad.complete_ns = bad.submit_ns;
            while (!view_.complete_ring().push(bad)) {
                std::this_thread::yield();
            }
            metrics_.failed.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        InFlight &job = jobs_[entry.slot];
        if (job.active) {
            // El cliente reutilizo un slot todavia en vuelo. Es un error de
            // protocolo del cliente; lo senalamos y seguimos.
            ipc::CompleteEntry bad{};
            bad.slot = entry.slot;
            bad.sequence = entry.sequence;
            bad.status = static_cast<int32_t>(HAILO_INVALID_OPERATION);
            bad.enqueue_ns = entry.enqueue_ns;
            bad.submit_ns = monotonic_ns();
            bad.complete_ns = bad.submit_ns;
            while (!view_.complete_ring().push(bad)) {
                std::this_thread::yield();
            }
            metrics_.failed.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        const hailo_status ready =
            model_->configured().wait_for_async_ready(timeout, 1);
        if (ready != HAILO_SUCCESS) {
            ipc::CompleteEntry bad{};
            bad.slot = entry.slot;
            bad.sequence = entry.sequence;
            bad.status = static_cast<int32_t>(ready);
            bad.enqueue_ns = entry.enqueue_ns;
            bad.submit_ns = monotonic_ns();
            bad.complete_ns = bad.submit_ns;
            while (!view_.complete_ring().push(bad)) {
                std::this_thread::yield();
            }
            metrics_.failed.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        job.sequence = entry.sequence;
        job.enqueue_ns = entry.enqueue_ns;
        job.submit_ns = monotonic_ns();
        job.done.store(false, std::memory_order_relaxed);

        const uint32_t slot = entry.slot;
        InFlight *const job_ptr = &job;
        auto result = model_->configured().run_async(
            model_->bindings(slot),
            [this, job_ptr](const hailort::AsyncInferCompletionInfo &info) {
                job_ptr->status.store(static_cast<int32_t>(info.status), std::memory_order_relaxed);
                job_ptr->complete_ns.store(monotonic_ns(), std::memory_order_relaxed);
                job_ptr->done.store(true, std::memory_order_release);
                // Despierta al hilo de despacho para que coseche sin sondear.
                completion_wakeup_.signal();
            });
        if (!result) {
            ipc::CompleteEntry bad{};
            bad.slot = slot;
            bad.sequence = entry.sequence;
            bad.status = static_cast<int32_t>(result.status());
            bad.enqueue_ns = entry.enqueue_ns;
            bad.submit_ns = job.submit_ns;
            bad.complete_ns = monotonic_ns();
            while (!view_.complete_ring().push(bad)) {
                std::this_thread::yield();
            }
            metrics_.failed.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        hailo_jobs_[slot] = std::move(result.release());
        if (in_flight_now_ == 0) {
            busy_since_ns_ = job.submit_ns; // el pipeline pasa de vacio a ocupado
        }
        job.active = true;
        ++in_flight_now_;
        metrics_.in_flight.store(in_flight_now_, std::memory_order_relaxed);
        metrics_.submitted.fetch_add(1, std::memory_order_relaxed);
        launched_any = true;
    }
    return launched_any;
}

void ClientSession::dispatch_loop()
{
    if (affinity_cpu_ >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(static_cast<size_t>(affinity_cpu_), &set);
        ::pthread_setaffinity_np(::pthread_self(), sizeof(set), &set);
    }

    ipc::SubmitRing &submit = view_.submit_ring();
    pollfd fds[2];
    fds[0].fd = submit_notifier_.fd();
    fds[0].events = POLLIN;
    fds[1].fd = completion_wakeup_.fd();
    fds[1].events = POLLIN;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        const size_t reaped = reap_completed();
        const bool launched = launch_pending();
        if (reaped > 0 || launched) {
            continue; // hubo progreso; vuelve a mirar sin dormir
        }

        // Nada que hacer. Antes de dormir se anuncia la espera y se vuelve a
        // mirar el anillo de envio: si el cliente encolo justo ahora, no
        // dormimos con trabajo pendiente. Es el mismo patron StoreLoad probado
        // en las pruebas de ipc, y se anuncia siempre (no solo en reposo) para
        // que la senal del cliente nos despierte al instante aunque haya
        // trabajos en vuelo.
        submit.announce_waiting();
        if (!submit.empty()) {
            submit.cancel_waiting();
            continue;
        }
        // Con trabajos en vuelo, completion_wakeup_ nos despierta al terminar
        // cada uno; el plazo corto es solo una red de seguridad. En reposo total
        // el plazo largo evita girar en vacio.
        const int timeout_ms = in_flight_now_ > 0 ? 50 : 500;
        do {
            const int ready = ::poll(fds, 2, timeout_ms);
            if (ready < 0 && errno == EINTR) {
                continue;
            }
            break;
        } while (true);
        submit.cancel_waiting();
        submit_notifier_.drain();
        completion_wakeup_.drain();
    }

    drain_in_flight();
    running_.store(false, std::memory_order_release);
}

void ClientSession::drain_in_flight()
{
    // Al parar, espera a que los trabajos lanzados terminen antes de devolver.
    // Si no, el modelo (y con el las arenas mapeadas) podria destruirse con DMA
    // en curso hacia esa memoria.
    const auto timeout = std::chrono::milliseconds(5000);
    for (uint32_t slot = 0; slot < granted_slots_; ++slot) {
        if (jobs_[slot].active) {
            hailo_jobs_[slot].wait(timeout);
            jobs_[slot].active = false;
        }
    }
    // Un ultimo cosechado para que las metricas cuadren, aunque el cliente ya
    // no lea el anillo.
    reap_completed();
}

void ClientSession::stop()
{
    if (!dispatcher_.joinable()) {
        return;
    }
    stop_requested_.store(true, std::memory_order_release);
    completion_wakeup_.signal();
    submit_notifier_.signal();
    dispatcher_.join();
}

} // namespace p5hrt::daemon
