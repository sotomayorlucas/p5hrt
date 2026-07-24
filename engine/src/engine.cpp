#include "p5hrt/engine/engine.hpp"

namespace p5hrt::engine {

Engine::Engine(const Config &config)
    : config_(config),
      scheduler_(config.queue_capacity, config.sched),
      traces_(config.trace_capacity),
      metrics_(config.metrics_pairs)
{
    // Pool de estado dimensionado para lo pendiente; add_backend lo amplía con
    // la capacidad en vuelo de cada modelo. Así state_for/free_state no asignan.
    requests_.resize(config.queue_capacity);
    completions_.resize(config.max_completions_per_step);
}

void Engine::add_backend(Backend *backend)
{
    const uint32_t id = backend->model_id();
    if (id >= backends_.size()) {
        backends_.resize(id + 1, nullptr);
        model_available_.resize(id + 1, 0);
        backend_capacity_.resize(id + 1, 0);
    }
    backends_[id] = backend;
    // Espacio de estado para los trabajos en vuelo de este modelo, además de los
    // pendientes. Idempotente por ranura: solo se amplía cuando esta ranura pide
    // más capacidad que en cualquier uso anterior, así reusar un model_id de una
    // sesión cerrada no crece el pool.
    const uint32_t capacity = backend->capacity();
    if (capacity > backend_capacity_[id]) {
        requests_.resize(requests_.size() + (capacity - backend_capacity_[id]));
        backend_capacity_[id] = capacity;
    }
}

void Engine::remove_backend(uint32_t model_id)
{
    if (model_id < backends_.size()) {
        backends_[model_id] = nullptr;
        model_available_[model_id] = 0;
    }
}

void Engine::set_client_quota(uint32_t client_id, uint32_t quota)
{
    scheduler_.set_client_quota(client_id, quota);
}

Backend *Engine::backend_for(uint32_t model_id) const
{
    return model_id < backends_.size() ? backends_[model_id] : nullptr;
}

Engine::RequestState *Engine::state_for(uint64_t request_id)
{
    for (RequestState &state : requests_) {
        if (state.active && state.request_id == request_id) {
            return &state;
        }
    }
    return nullptr;
}

Engine::RequestState *Engine::free_state()
{
    for (RequestState &state : requests_) {
        if (!state.active) {
            return &state;
        }
    }
    return nullptr;
}

bool Engine::submit(const Submission &submission)
{
    Backend *backend = backend_for(submission.model_id);
    if (backend == nullptr) {
        metrics_.on_reject(submission.client_id, submission.model_id);
        return false;
    }

    RequestState *state = free_state();
    if (state == nullptr) {
        metrics_.on_reject(submission.client_id, submission.model_id);
        return false;
    }

    scheduler::Request request;
    request.id = submission.request_id;
    request.model_id = submission.model_id;
    request.client_id = submission.client_id;
    request.priority = submission.priority;
    request.enqueue_ns = submission.enqueue_ns;
    request.deadline_ns = submission.deadline_ns;

    if (!scheduler_.submit(request)) {
        metrics_.on_reject(submission.client_id, submission.model_id);
        return false;
    }

    state->active = true;
    state->request_id = submission.request_id;
    state->client_id = submission.client_id;
    state->model_id = submission.model_id;
    state->priority = submission.priority;
    state->status = 0;
    state->capture_ns = submission.capture_ns;
    state->enqueue_ns = submission.enqueue_ns;
    state->schedule_ns = 0;
    state->submit_ns = 0;
    state->token = submission.token;
    metrics_.on_submit(submission.client_id, submission.model_id);
    return true;
}

Engine::StepResult Engine::step(uint64_t now_ns)
{
    StepResult result;

    // 1. Cosechar finalizaciones de todos los backends.
    for (Backend *backend : backends_) {
        if (backend == nullptr) {
            continue;
        }
        size_t got = 0;
        do {
            got = backend->poll(completions_.data(), completions_.size());
            for (size_t i = 0; i < got; ++i) {
                const Completion &completion = completions_[i];
                RequestState *state = state_for(completion.request_id);
                if (state == nullptr) {
                    continue; // finalización huérfana; no debería pasar
                }
                TraceRecord record;
                record.request_id = state->request_id;
                record.client_id = state->client_id;
                record.model_id = state->model_id;
                record.priority = state->priority;
                record.status = completion.status;
                record.token = state->token;
                record.capture_ns = state->capture_ns;
                record.enqueue_ns = state->enqueue_ns;
                record.schedule_ns = state->schedule_ns;
                record.submit_ns = state->submit_ns;
                record.complete_ns = completion.complete_ns;

                traces_.record(record);
                metrics_.on_complete(record);
                scheduler_.complete(state->client_id);
                if (on_result_) {
                    on_result_(record);
                }
                state->active = false;
                ++result.completed;
            }
        } while (got == completions_.size()); // vaciar del todo si vino lleno
    }

    // 2. Disponibilidad por modelo: un modelo con hueco en vuelo puede recibir.
    for (size_t id = 0; id < backends_.size(); ++id) {
        Backend *backend = backends_[id];
        model_available_[id] =
            (backend != nullptr && backend->in_flight() < backend->capacity()) ? 1 : 0;
    }

    // Trabajos en vuelo totales ahora mismo, para respetar el tope global.
    uint32_t total_in_flight = 0;
    for (Backend *backend : backends_) {
        if (backend != nullptr) {
            total_in_flight += backend->in_flight();
        }
    }

    // 3. Lanzar mientras el planificador tenga trabajo elegible y no se supere el
    // tope global de trabajos en vuelo.
    while (true) {
        if (config_.max_total_in_flight != 0 && total_in_flight >= config_.max_total_in_flight) {
            break;
        }
        scheduler::Request request;
        if (!scheduler_.pick(now_ns, active_model_, request, &model_available_)) {
            break;
        }
        Backend *backend = backend_for(request.model_id);
        RequestState *state = state_for(request.id);
        if (backend == nullptr || state == nullptr) {
            continue; // inconsistencia; el planificador ya la sacó de pendientes
        }
        state->schedule_ns = now_ns;
        state->submit_ns = now_ns;
        if (!backend->launch(request.id, state->token, now_ns)) {
            // Fallo al lanzar pese a la disponibilidad. Se cuenta como
            // finalización con error, que libera la cuota que pick reservó al
            // cliente, y se marca el modelo lleno para no reintentar en bucle.
            TraceRecord record;
            record.request_id = state->request_id;
            record.client_id = state->client_id;
            record.model_id = state->model_id;
            record.priority = state->priority;
            record.status = -1;
            record.token = state->token;
            record.capture_ns = state->capture_ns;
            record.enqueue_ns = state->enqueue_ns;
            record.schedule_ns = now_ns;
            record.submit_ns = now_ns;
            record.complete_ns = now_ns;
            traces_.record(record);
            metrics_.on_complete(record);
            scheduler_.complete(state->client_id);
            if (on_result_) {
                on_result_(record);
            }
            state->active = false;
            model_available_[request.model_id] = 0;
            continue;
        }
        active_model_ = request.model_id;
        ++total_in_flight;
        if (backend->in_flight() >= backend->capacity()) {
            model_available_[request.model_id] = 0;
        }
        ++result.launched;
    }

    return result;
}

} // namespace p5hrt::engine
