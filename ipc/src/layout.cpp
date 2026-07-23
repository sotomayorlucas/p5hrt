#include "p5hrt/ipc/layout.hpp"

#include "p5hrt/ipc/ring.hpp"

#include <unistd.h>

namespace p5hrt::ipc {

namespace {

uint64_t page_size()
{
    static const uint64_t cached = static_cast<uint64_t>(::sysconf(_SC_PAGESIZE));
    return cached;
}

uint64_t round_up(uint64_t value, uint64_t multiple)
{
    return ((value + multiple - 1) / multiple) * multiple;
}

bool is_power_of_two(uint32_t value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

} // namespace

uint64_t page_aligned_stride(uint64_t bytes_per_slot)
{
    return round_up(bytes_per_slot, page_size());
}

bool compute_layout(uint32_t slot_count, uint32_t ring_capacity, uint64_t input_bytes_per_slot,
                    uint64_t output_bytes_per_slot, SegmentLayout &layout)
{
    if (slot_count == 0 || !is_power_of_two(ring_capacity) || ring_capacity < slot_count) {
        return false;
    }
    if (input_bytes_per_slot == 0 || output_bytes_per_slot == 0) {
        return false;
    }

    const uint64_t page = page_size();

    layout = SegmentLayout{};
    layout.magic = kSegmentMagic;
    layout.layout_version = kLayoutVersion;
    layout.slot_count = slot_count;
    layout.ring_capacity = ring_capacity;
    layout.input_bytes_per_slot = input_bytes_per_slot;
    layout.output_bytes_per_slot = output_bytes_per_slot;

    uint64_t offset = round_up(sizeof(SegmentLayout), kCacheLine);
    layout.submit_ring_offset = offset;
    offset += SubmitRing::bytes_for(ring_capacity);
    offset = round_up(offset, kCacheLine);

    layout.complete_ring_offset = offset;
    offset += CompleteRing::bytes_for(ring_capacity);

    // Las arenas empiezan en pagina y ocupan un numero entero de paginas por
    // slot. HailoRT lo exige para los buffers de salida —escribe hasta el
    // final de la ultima pagina— y de paso evita que dos slots compartan
    // pagina, lo que haria que el registro de DMA de uno afectara al otro.
    offset = round_up(offset, page);
    layout.input_arena_offset = offset;
    const uint64_t input_stride = round_up(input_bytes_per_slot, page);
    offset += input_stride * slot_count;

    offset = round_up(offset, page);
    layout.output_arena_offset = offset;
    const uint64_t output_stride = round_up(output_bytes_per_slot, page);
    offset += output_stride * slot_count;

    layout.total_bytes = round_up(offset, page);
    return true;
}

bool validate_layout(const SegmentLayout &layout, uint64_t mapped_bytes)
{
    if (layout.magic != kSegmentMagic || layout.layout_version != kLayoutVersion) {
        return false;
    }
    if (layout.slot_count == 0 || !is_power_of_two(layout.ring_capacity) ||
        layout.ring_capacity < layout.slot_count) {
        return false;
    }
    if (layout.input_bytes_per_slot == 0 || layout.output_bytes_per_slot == 0) {
        return false;
    }
    if (layout.total_bytes > mapped_bytes) {
        return false;
    }

    // Recalcular y comparar es mas seguro que validar campo a campo: si la
    // cabecera recibida no es exactamente la que produciria compute_layout con
    // esos parametros, se rechaza.
    SegmentLayout expected{};
    if (!compute_layout(layout.slot_count, layout.ring_capacity, layout.input_bytes_per_slot,
                        layout.output_bytes_per_slot, expected)) {
        return false;
    }
    return expected.submit_ring_offset == layout.submit_ring_offset &&
           expected.complete_ring_offset == layout.complete_ring_offset &&
           expected.input_arena_offset == layout.input_arena_offset &&
           expected.output_arena_offset == layout.output_arena_offset &&
           expected.total_bytes == layout.total_bytes;
}

} // namespace p5hrt::ipc
