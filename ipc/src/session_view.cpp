#include "p5hrt/ipc/session_view.hpp"

#include <cstring>

namespace p5hrt::ipc {

void SessionView::bind(void *base)
{
    base_ = static_cast<uint8_t *>(base);
    submit_ring_ = SubmitRing(base_ + layout_.submit_ring_offset, layout_.ring_capacity);
    complete_ring_ = CompleteRing(base_ + layout_.complete_ring_offset, layout_.ring_capacity);
    input_stride_ = page_aligned_stride(layout_.input_bytes_per_slot);
    output_stride_ = page_aligned_stride(layout_.output_bytes_per_slot);
}

bool SessionView::initialize(void *base, uint64_t mapped_bytes, const SegmentLayout &layout,
                             std::string &error)
{
    if (base == nullptr) {
        error = "segmento no mapeado";
        return false;
    }
    if (!validate_layout(layout, mapped_bytes)) {
        error = "la disposicion calculada no es coherente con el segmento";
        return false;
    }
    layout_ = layout;
    std::memcpy(base, &layout_, sizeof(layout_));
    bind(base);
    submit_ring_.initialize();
    complete_ring_.initialize();
    return true;
}

bool SessionView::attach(void *base, uint64_t mapped_bytes, std::string &error)
{
    if (base == nullptr) {
        error = "segmento no mapeado";
        return false;
    }
    if (mapped_bytes < sizeof(SegmentLayout)) {
        error = "el segmento es mas pequeno que su propia cabecera";
        return false;
    }

    SegmentLayout received{};
    std::memcpy(&received, base, sizeof(received));
    if (!validate_layout(received, mapped_bytes)) {
        error = "la cabecera del segmento no supera la validacion";
        return false;
    }

    layout_ = received;
    bind(base);
    return true;
}

} // namespace p5hrt::ipc
