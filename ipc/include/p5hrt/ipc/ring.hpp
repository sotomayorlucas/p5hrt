#pragma once

#include "p5hrt/ipc/layout.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace p5hrt::ipc {

// Cabecera de un anillo SPSC alojado en memoria compartida.
//
// Cada indice va en su propia linea de cache: si productor y consumidor
// compartieran linea, cada envio invalidaria la cache del otro extremo.
//
// Los indices crecen de forma monotona y se enmascaran al indexar. Asi la
// distincion entre vacio y lleno es directa (tail - head) sin desperdiciar una
// posicion ni necesitar un contador aparte.
struct RingHeader {
    alignas(kCacheLine) std::atomic<uint32_t> head; // proximo a consumir
    alignas(kCacheLine) std::atomic<uint32_t> tail; // proximo a producir
    // 1 cuando el consumidor esta a punto de bloquearse. El productor solo
    // paga la llamada al sistema de despertar si esta bandera esta puesta.
    alignas(kCacheLine) std::atomic<uint32_t> consumer_waiting;
    // Veces que el productor encontro el anillo lleno. Es la senal de
    // backpressure que el informe tiene que ensenar.
    alignas(kCacheLine) std::atomic<uint64_t> overflow_count;
};

// Vista sobre un anillo que vive en memoria compartida.
//
// Construir el objeto no reserva nada: solo apunta a memoria que ya existe.
// Es deliberadamente un tipo trivial de copiar, para que quede claro que no
// posee nada.
//
// Colocar std::atomic sobre memoria compartida entre procesos es, en rigor,
// terreno que el estandar no cubre. En la practica funciona en toda plataforma
// donde std::atomic<uint32_t>::is_always_lock_free sea cierto y ambos procesos
// usen el mismo ABI, que es exactamente nuestro caso: un unico binario ARM64.
template <typename Entry>
class RingView {
public:
    static_assert(std::atomic<uint32_t>::is_always_lock_free,
                  "el anillo compartido necesita atomicos sin cerrojo");

    RingView() = default;

    RingView(void *base, uint32_t capacity)
        : header_(static_cast<RingHeader *>(base)),
          entries_(reinterpret_cast<Entry *>(static_cast<char *>(base) + sizeof(RingHeader))),
          mask_(capacity - 1),
          capacity_(capacity)
    {
    }

    static size_t bytes_for(uint32_t capacity)
    {
        return sizeof(RingHeader) + static_cast<size_t>(capacity) * sizeof(Entry);
    }

    // Solo el daemon, y solo antes de entregar el descriptor al cliente.
    void initialize()
    {
        header_->head.store(0, std::memory_order_relaxed);
        header_->tail.store(0, std::memory_order_relaxed);
        header_->consumer_waiting.store(0, std::memory_order_relaxed);
        header_->overflow_count.store(0, std::memory_order_relaxed);
    }

    bool valid() const { return header_ != nullptr; }
    uint32_t capacity() const { return capacity_; }

    // Lado productor. Devuelve false si el anillo esta lleno, y en ese caso
    // incrementa el contador de desbordes: el que llama decide si descarta,
    // espera o degrada.
    bool push(const Entry &entry)
    {
        const uint32_t tail = header_->tail.load(std::memory_order_relaxed);
        const uint32_t head = header_->head.load(std::memory_order_acquire);
        if (tail - head >= capacity_) {
            header_->overflow_count.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        entries_[tail & mask_] = entry;
        // release: el consumidor que vea este tail vera tambien la entrada.
        header_->tail.store(tail + 1, std::memory_order_release);
        return true;
    }

    // Lado consumidor.
    bool pop(Entry &entry)
    {
        const uint32_t head = header_->head.load(std::memory_order_relaxed);
        const uint32_t tail = header_->tail.load(std::memory_order_acquire);
        if (head == tail) {
            return false;
        }
        entry = entries_[head & mask_];
        header_->head.store(head + 1, std::memory_order_release);
        return true;
    }

    bool empty() const
    {
        return header_->head.load(std::memory_order_acquire) ==
               header_->tail.load(std::memory_order_acquire);
    }

    uint32_t size() const
    {
        const uint32_t tail = header_->tail.load(std::memory_order_acquire);
        const uint32_t head = header_->head.load(std::memory_order_acquire);
        return tail - head;
    }

    uint64_t overflow_count() const
    {
        return header_->overflow_count.load(std::memory_order_relaxed);
    }

    // Protocolo de espera, lado consumidor. Se anuncia antes de bloquearse y
    // vuelve a mirar: sin esa segunda comprobacion, un envio que ocurra entre
    // el primer sondeo y el anuncio se perderia y el consumidor dormiria con
    // trabajo pendiente.
    //
    // El fence seq_cst no es adorno. Este protocolo es el patron StoreLoad de
    // Dekker: el consumidor escribe el flag y despues lee los indices del
    // anillo; el productor escribe los indices (en push) y despues lee el flag.
    // Marcar solo el flag como seq_cst no basta, porque los indices son
    // acquire/release y en ARM la escritura del flag puede reordenarse despues
    // de la lectura de los indices. Sin el fence, ambos lados pueden fallar a
    // la vez: el consumidor duerme creyendo el anillo vacio mientras el
    // productor omite el despertar creyendo que nadie espera. Es un cuelgue que
    // aparece una vez cada varias ejecuciones. El fence en los dos lados impone
    // el orden total que lo impide: o el consumidor ve el push, o el productor
    // ve el flag.
    void announce_waiting()
    {
        header_->consumer_waiting.store(1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
    }
    void cancel_waiting() { header_->consumer_waiting.store(0, std::memory_order_relaxed); }

    // Protocolo de espera, lado productor. El fence tiene que ejecutarse entre
    // el push (que dejo el nuevo indice) y esta lectura del flag; ver la nota
    // de announce_waiting.
    bool should_wake_consumer()
    {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (header_->consumer_waiting.load(std::memory_order_relaxed) == 0) {
            return false;
        }
        return header_->consumer_waiting.exchange(0, std::memory_order_acq_rel) == 1;
    }

private:
    RingHeader *header_ = nullptr;
    Entry *entries_ = nullptr;
    uint32_t mask_ = 0;
    uint32_t capacity_ = 0;
};

using SubmitRing = RingView<SubmitEntry>;
using CompleteRing = RingView<CompleteEntry>;

} // namespace p5hrt::ipc
