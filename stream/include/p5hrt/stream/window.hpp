#pragma once

#include "p5hrt/page_buffer.hpp"
#include "p5hrt/stream/sample_history.hpp"

#include <cstdint>

namespace p5hrt::stream {

struct WindowSpec {
    // Muestras por ventana. Es la dimension temporal del tensor de entrada.
    uint32_t count = 0;
    // Muestras nuevas entre ventana y ventana. stride == count da ventanas no
    // superpuestas; stride < count, deslizantes; stride == 1, una por muestra.
    uint32_t stride = 0;
    // Reintentos ante una lectura rota antes de rendirse. A ritmos de
    // telemetria una sola relectura basta y sobra.
    uint32_t max_retries = 8;
};

struct WindowResult {
    uint64_t window_index = 0;     // cuantas ventanas se han emitido, monotono
    uint64_t newest_sample_ns = 0; // timestamp de la muestra mas reciente
    uint64_t oldest_sample_ns = 0; // timestamp de la mas antigua de la ventana
    uint64_t built_at_ns = 0;      // instante en que la ventana quedo construida
    uint32_t retries = 0;          // relecturas por lectura rota
};

// Construye ventanas de una fuente hacia un tensor de tamano fijo, preasignado.
//
// No bloquea y no asigna en try_build: si no hay muestras nuevas suficientes,
// devuelve false y el que llama vuelve a intentarlo cuando toque. Si el
// consumidor se retrasa, emite una sola ventana con las muestras mas frescas y
// contabiliza las intermedias como descartadas, en vez de acumular una cola sin
// fin. Esa es la politica de perdida por defecto del plano de ventanas:
// clasificar el estado actual importa mas que no perderse ninguno.
class Windower {
public:
    Windower(SampleHistory &history, WindowSpec spec);

    // Tensor de salida: count * feature_count valores, orden [muestra][feature].
    const float *tensor() const { return reinterpret_cast<const float *>(tensor_.data()); }
    float *tensor() { return reinterpret_cast<float *>(tensor_.data()); }
    const uint64_t *timestamps() const
    {
        return reinterpret_cast<const uint64_t *>(timestamps_.data());
    }
    uint32_t sample_count() const { return spec_.count; }
    uint32_t feature_count() const { return history_.feature_count(); }
    size_t tensor_values() const
    {
        return static_cast<size_t>(spec_.count) * history_.feature_count();
    }

    // Intenta construir la siguiente ventana. Devuelve true y rellena `result`
    // si habia muestras nuevas suficientes; false si no, o si la lectura se
    // rompio mas veces que max_retries.
    bool try_build(WindowResult &result);

    uint64_t windows_emitted() const { return emitted_; }
    uint64_t windows_skipped() const { return skipped_; }
    uint64_t torn_reads() const { return torn_reads_; }

private:
    SampleHistory &history_;
    WindowSpec spec_;
    PageBuffer tensor_;     // float x count x feature_count
    PageBuffer timestamps_; // uint64 x count

    // Indice de escritura de la fuente en el que estara lista la proxima
    // ventana. Empieza en count (la primera ventana necesita count muestras).
    uint64_t next_end_ = 0;
    uint64_t emitted_ = 0;
    uint64_t skipped_ = 0;
    uint64_t torn_reads_ = 0;
};

} // namespace p5hrt::stream
