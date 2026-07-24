#include "p5hrt/hailo_backend.hpp"

#include "p5hrt/clock.hpp"

#include <unistd.h>

#include <chrono>
#include <cstdint>

namespace p5hrt {

HailoBackend::HailoBackend(uint32_t model_id, std::unique_ptr<HefSession> session)
    : model_id_(model_id), session_(std::move(session)), slots_(session_->slots()),
      jobs_(session_->slots())
{
}

HailoBackend::~HailoBackend()
{
    // Esperar a que los trabajos en vuelo terminen antes de soltar los buffers:
    // el DMA no debe seguir escribiendo en memoria liberada.
    const auto timeout = std::chrono::milliseconds(5000);
    for (size_t slot = 0; slot < slots_.size(); ++slot) {
        if (slots_[slot].busy) {
            jobs_[slot].wait(timeout);
        }
    }
}

bool HailoBackend::launch(uint64_t request_id, uint32_t token, uint64_t submit_ns)
{
    // El token es el slot donde el cliente puso su tensor: se corre esa binding
    // concreta, que apunta a la arena del cliente. Un slot ocupado sería un error
    // del cliente (reusó un slot en vuelo); se rechaza en vez de pisar el tensor.
    const uint32_t slot = token;
    if (slot >= slots_.size() || slots_[slot].busy) {
        return false;
    }

    SlotState &state = slots_[slot];
    state.request_id = request_id;
    state.submit_ns = submit_ns;
    state.done.store(false, std::memory_order_relaxed);

    SlotState *const state_ptr = &state;
    auto result = session_->configured().run_async(
        session_->bindings(slot),
        [state_ptr, this](const hailort::AsyncInferCompletionInfo &info) {
            state_ptr->status.store(static_cast<int32_t>(info.status), std::memory_order_relaxed);
            state_ptr->complete_ns.store(monotonic_ns(), std::memory_order_relaxed);
            state_ptr->done.store(true, std::memory_order_release);
            if (completion_fd_ >= 0) {
                const uint64_t one = 1;
                [[maybe_unused]] ssize_t written = ::write(completion_fd_, &one, sizeof(one));
            }
        });
    if (!result) {
        return false;
    }
    jobs_[slot] = std::move(result.release());
    state.busy = true;
    in_flight_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

size_t HailoBackend::poll(engine::Completion *out, size_t max)
{
    size_t n = 0;
    for (size_t slot = 0; slot < slots_.size() && n < max; ++slot) {
        SlotState &state = slots_[slot];
        if (!state.busy || !state.done.load(std::memory_order_acquire)) {
            continue;
        }
        out[n].request_id = state.request_id;
        out[n].status = state.status.load(std::memory_order_relaxed);
        out[n].complete_ns = state.complete_ns.load(std::memory_order_relaxed);
        ++n;

        state.busy = false;
        jobs_[slot] = hailort::AsyncInferJob(); // el trabajo ya terminó; no bloquea
        in_flight_.fetch_sub(1, std::memory_order_relaxed);
        last_completed_slot_ = static_cast<int>(slot);
    }
    return n;
}

} // namespace p5hrt
