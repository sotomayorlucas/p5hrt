#pragma once

#include <cstddef>
#include <cstdint>

// Disposicion del segmento de memoria compartida entre p5hrtd y un cliente.
//
// La idea central: el daemon crea el segmento con memfd, lo mapea, lo registra
// para DMA y apunta los bindings de HailoRT directamente a las arenas de
// tensores. El cliente mapea el mismo descriptor y escribe su entrada ahi
// dentro. La NPU lee de la misma memoria fisica en la que escribio el cliente.
// No hay copia ni serializacion en ningun punto del camino.
//
// El segmento lo crea y lo posee el daemon. Eso no es un detalle de
// implementacion: si el cliente muere con trabajos en vuelo, el mapeo del
// daemon sigue vivo y el DMA en curso continua apuntando a memoria valida.
namespace p5hrt::ipc {

// "P5HR" en little endian.
inline constexpr uint32_t kSegmentMagic = 0x52483550U;
inline constexpr uint32_t kLayoutVersion = 1;

// Tamano de linea de cache del Cortex-A76. Separa los indices de productor y
// consumidor para que no compartan linea.
inline constexpr size_t kCacheLine = 64;

// Lo que el cliente pone en el anillo de envio.
struct SubmitEntry {
    uint32_t slot;
    uint32_t sequence;
    // Momento en que el cliente encolo, en el reloj monotonico. Permite
    // separar despues el tiempo de cola del tiempo de inferencia.
    uint64_t enqueue_ns;
};
static_assert(sizeof(SubmitEntry) == 16, "SubmitEntry debe caber sin relleno");

// Lo que el daemon devuelve en el anillo de finalizacion.
struct CompleteEntry {
    uint32_t slot;
    uint32_t sequence;
    // hailo_status tal cual, para que el cliente pueda distinguir un fallo de
    // inferencia de un fallo de protocolo.
    int32_t status;
    uint32_t reserved;
    uint64_t enqueue_ns;  // copiado del SubmitEntry
    uint64_t submit_ns;   // cuando el daemon llamo a run_async
    uint64_t complete_ns; // cuando HailoRT notifico el fin
};
static_assert(sizeof(CompleteEntry) == 40, "CompleteEntry debe caber sin relleno");

// Cabecera del segmento. La escribe el daemon una sola vez, antes de entregar
// el descriptor; el cliente solo la lee. Por eso es POD sin atomicos: no hay
// escritura concurrente sobre ella.
struct SegmentLayout {
    uint32_t magic;
    uint32_t layout_version;
    uint32_t slot_count;
    // Potencia de dos, mayor o igual que slot_count. Que el anillo tenga hueco
    // para todos los slots hace imposible que el envio se bloquee por anillo
    // lleno cuando el cliente respeta su propio conjunto de slots libres.
    uint32_t ring_capacity;
    uint64_t input_bytes_per_slot;
    uint64_t output_bytes_per_slot;
    uint64_t submit_ring_offset;
    uint64_t complete_ring_offset;
    uint64_t input_arena_offset;
    uint64_t output_arena_offset;
    uint64_t total_bytes;
};

// Calcula los desplazamientos de todas las regiones. Determinista: daemon y
// cliente derivan la misma disposicion de los mismos cuatro numeros, y el
// cliente ademas la valida contra la cabecera que recibe.
//
// Devuelve false si los parametros son incoherentes (slot_count cero,
// ring_capacity no potencia de dos o menor que slot_count).
bool compute_layout(uint32_t slot_count, uint32_t ring_capacity, uint64_t input_bytes_per_slot,
                    uint64_t output_bytes_per_slot, SegmentLayout &layout);

// Comprueba que una cabecera recibida es coherente consigo misma y cabe en un
// segmento de `mapped_bytes`. El cliente la usa antes de tocar nada: la
// cabecera viene de otro proceso y no se da por buena.
bool validate_layout(const SegmentLayout &layout, uint64_t mapped_bytes);

// Separacion real entre dos slots consecutivos de una arena: el tamano del
// tensor redondeado hacia arriba a pagina. Daemon y cliente tienen que
// derivarla igual, asi que vive aqui y no duplicada en cada lado.
uint64_t page_aligned_stride(uint64_t bytes_per_slot);

} // namespace p5hrt::ipc
