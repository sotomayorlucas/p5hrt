#include "p5hrt/scheduler/scheduler.hpp"

namespace p5hrt::scheduler {

namespace {

// Peso de la prioridad base frente a los escalones de envejecimiento. Un nivel
// de prioridad vale kPriorityWeight escalones: una solicitud de prioridad baja
// necesita esperar kPriorityWeight cuantos de envejecimiento para alcanzar a una
// de un nivel superior. Suficiente para que la prioridad mande en el caso
// normal, finito para que el envejecimiento acabe rescatando a las postergadas.
constexpr uint64_t kPriorityWeight = 16;

} // namespace

Scheduler::Scheduler(uint32_t capacity, const Config &config)
    : config_(config), slots_(capacity)
{
}

void Scheduler::set_client_quota(uint32_t client_id, uint32_t quota)
{
    if (client_id >= client_quota_.size()) {
        client_quota_.resize(client_id + 1, 0);
    }
    client_quota_[client_id] = quota;
}

uint32_t Scheduler::client_quota(uint32_t client_id) const
{
    if (client_id < client_quota_.size() && client_quota_[client_id] > 0) {
        return client_quota_[client_id];
    }
    return config_.default_client_quota;
}

uint32_t Scheduler::client_in_flight(uint32_t client_id) const
{
    return client_id < client_in_flight_.size() ? client_in_flight_[client_id] : 0;
}

void Scheduler::adjust_in_flight(uint32_t client_id, int delta)
{
    if (client_id >= client_in_flight_.size()) {
        client_in_flight_.resize(client_id + 1, 0);
    }
    if (delta > 0) {
        client_in_flight_[client_id] += static_cast<uint32_t>(delta);
        in_flight_total_ += static_cast<uint32_t>(delta);
    } else {
        const uint32_t magnitude = static_cast<uint32_t>(-delta);
        // No bajar de cero: un complete de más no debe envolver el contador.
        if (client_in_flight_[client_id] >= magnitude) {
            client_in_flight_[client_id] -= magnitude;
            in_flight_total_ -= magnitude;
        }
    }
}

uint64_t Scheduler::effective_priority(const Request &request, uint64_t now_ns,
                                       uint32_t active_model) const
{
    const uint64_t base = static_cast<uint64_t>(request.priority) * kPriorityWeight;
    const uint64_t waited = now_ns > request.enqueue_ns ? now_ns - request.enqueue_ns : 0;
    const uint64_t aging = waited / config_.aging_quantum_ns;
    const uint64_t bonus =
        (active_model != 0 && request.model_id == active_model) ? config_.active_model_bonus : 0;
    return base + aging + bonus;
}

bool Scheduler::submit(const Request &request)
{
    ++stats_.submitted;
    for (Slot &slot : slots_) {
        if (!slot.active) {
            slot.request = request;
            slot.active = true;
            ++pending_count_;
            return true;
        }
    }
    ++stats_.rejected_full;
    return false;
}

bool Scheduler::pick(uint64_t now_ns, uint32_t active_model, Request &out,
                     const std::vector<uint8_t> *model_available)
{
    const Slot *best = nullptr;
    uint64_t best_priority = 0;

    for (const Slot &slot : slots_) {
        if (!slot.active) {
            continue;
        }
        // Saltar clientes que ya están en su cuota: así uno lento o agresivo no
        // bloquea a los demás, que siguen siendo elegibles.
        if (client_in_flight(slot.request.client_id) >= client_quota(slot.request.client_id)) {
            continue;
        }
        // Saltar modelos sin capacidad de lanzar ahora mismo.
        if (model_available != nullptr) {
            const uint32_t model = slot.request.model_id;
            if (model >= model_available->size() || (*model_available)[model] == 0) {
                continue;
            }
        }

        const uint64_t priority = effective_priority(slot.request, now_ns, active_model);
        if (best == nullptr || priority > best_priority) {
            best = &slot;
            best_priority = priority;
            continue;
        }
        if (priority == best_priority) {
            // Desempates deterministas: primero el plazo más cercano (un plazo
            // cuenta como más urgente que no tener plazo), después el orden de
            // llegada (FIFO). Así el resultado no depende del orden de escaneo.
            const Request &candidate = slot.request;
            const Request &current = best->request;
            const bool cand_has_dl = candidate.deadline_ns != 0;
            const bool curr_has_dl = current.deadline_ns != 0;
            if (cand_has_dl != curr_has_dl) {
                if (cand_has_dl) {
                    best = &slot;
                }
            } else if (cand_has_dl && curr_has_dl) {
                if (candidate.deadline_ns < current.deadline_ns) {
                    best = &slot;
                }
            } else if (candidate.enqueue_ns < current.enqueue_ns) {
                best = &slot;
            }
        }
    }

    if (best == nullptr) {
        return false;
    }

    out = best->request;
    const uint64_t waited = now_ns > out.enqueue_ns ? now_ns - out.enqueue_ns : 0;
    if (waited > stats_.max_wait_ns) {
        stats_.max_wait_ns = waited;
    }
    if (out.deadline_ns != 0 && now_ns > out.deadline_ns) {
        ++stats_.deadline_missed;
    }

    // Sacar de pendientes y contar en vuelo.
    const size_t index = static_cast<size_t>(best - slots_.data());
    slots_[index].active = false;
    --pending_count_;
    adjust_in_flight(out.client_id, +1);
    ++stats_.scheduled;
    return true;
}

void Scheduler::complete(uint32_t client_id)
{
    adjust_in_flight(client_id, -1);
    ++stats_.completed;
}

bool Scheduler::cancel(uint64_t request_id)
{
    for (Slot &slot : slots_) {
        if (slot.active && slot.request.id == request_id) {
            slot.active = false;
            --pending_count_;
            return true;
        }
    }
    return false;
}

} // namespace p5hrt::scheduler
