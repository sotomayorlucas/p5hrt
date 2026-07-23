#pragma once

#include "p5hrt/ipc/layout.hpp"
#include "p5hrt/ipc/ring.hpp"

#include <cstdint>
#include <string>

namespace p5hrt::ipc {

// Vista sobre un segmento ya mapeado: cabecera, anillos y arenas de tensores.
//
// No posee memoria. El daemon la inicializa; el cliente se engancha validando
// la cabecera antes de tocar nada, porque esa cabecera viene de otro proceso.
class SessionView {
public:
    SessionView() = default;

    // Lado daemon: escribe la cabecera e inicializa los anillos. Debe hacerse
    // antes de entregar el descriptor al cliente.
    bool initialize(void *base, uint64_t mapped_bytes, const SegmentLayout &layout,
                    std::string &error);

    // Lado cliente: lee la cabecera, la valida y engancha los anillos.
    bool attach(void *base, uint64_t mapped_bytes, std::string &error);

    bool valid() const { return base_ != nullptr; }
    const SegmentLayout &layout() const { return layout_; }

    SubmitRing &submit_ring() { return submit_ring_; }
    CompleteRing &complete_ring() { return complete_ring_; }
    // Los contadores de tamano y desborde son solo lectura y las metricas se
    // recogen desde un metodo const; de ahi las sobrecargas constantes.
    const SubmitRing &submit_ring() const { return submit_ring_; }
    const CompleteRing &complete_ring() const { return complete_ring_; }

    bool valid_slot(uint32_t slot) const { return slot < layout_.slot_count; }

    uint8_t *input(uint32_t slot)
    {
        return base_ + layout_.input_arena_offset + input_stride_ * slot;
    }
    uint8_t *output(uint32_t slot)
    {
        return base_ + layout_.output_arena_offset + output_stride_ * slot;
    }

    uint64_t input_stride() const { return input_stride_; }
    uint64_t output_stride() const { return output_stride_; }
    // Bytes reservados para toda la arena, que es lo que hay que registrar
    // para DMA de una sola vez en lugar de slot a slot.
    uint64_t input_arena_bytes() const { return input_stride_ * layout_.slot_count; }
    uint64_t output_arena_bytes() const { return output_stride_ * layout_.slot_count; }

private:
    void bind(void *base);

    uint8_t *base_ = nullptr;
    SegmentLayout layout_{};
    SubmitRing submit_ring_;
    CompleteRing complete_ring_;
    uint64_t input_stride_ = 0;
    uint64_t output_stride_ = 0;
};

} // namespace p5hrt::ipc
