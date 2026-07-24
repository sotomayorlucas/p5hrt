#pragma once

#include "p5hrt/engine/backend.hpp"
#include "p5hrt/hef_session.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace p5hrt {

// Adaptador de un HefSession a la interfaz Backend del despachador. Es el único
// puente con el dispositivo que necesita el Engine: envuelve run_async y expone
// finalizaciones por poll().
//
// Un backend por modelo. Los slots son los del HefSession; el despachador nunca
// lanza más de capacity() a la vez, así que launch() no falla por saturación.
// Los callbacks de HailoRT corren en sus hilos y solo marcan el slot; poll(),
// llamado por el hilo de despacho, construye las finalizaciones. Mismo patrón
// SPSC que el daemon de MVP 1.
class HailoBackend : public engine::Backend {
public:
    HailoBackend(uint32_t model_id, std::unique_ptr<HefSession> session);
    ~HailoBackend() override;

    uint32_t model_id() const override { return model_id_; }
    uint32_t capacity() const override { return static_cast<uint32_t>(slots_.size()); }
    uint32_t in_flight() const override { return in_flight_.load(std::memory_order_relaxed); }

    bool launch(uint64_t request_id, uint32_t token, uint64_t submit_ns) override;
    size_t poll(engine::Completion *out, size_t max) override;

    HefSession &session() { return *session_; }

    // Descriptor eventfd que se escribe desde el callback de HailoRT al terminar
    // un trabajo, para que el despachador central despierte y coseche sin
    // sondear. -1 lo desactiva.
    void set_completion_fd(int fd) { completion_fd_ = fd; }

    // El slot del HefSession que atendió a la última finalización devuelta por
    // poll. El daemon lo usa para saber de qué arena leer el resultado. -1 si no
    // aplica.
    int last_completed_slot() const { return last_completed_slot_; }

private:
    struct SlotState {
        bool busy = false;
        uint64_t request_id = 0;
        uint64_t submit_ns = 0;
        std::atomic<uint64_t> complete_ns{0};
        std::atomic<int32_t> status{0};
        std::atomic<bool> done{false};
    };

    uint32_t model_id_;
    std::unique_ptr<HefSession> session_;
    std::vector<SlotState> slots_;
    std::vector<hailort::AsyncInferJob> jobs_;
    std::atomic<uint32_t> in_flight_{0};
    int last_completed_slot_ = -1;
    int completion_fd_ = -1;
};

} // namespace p5hrt
