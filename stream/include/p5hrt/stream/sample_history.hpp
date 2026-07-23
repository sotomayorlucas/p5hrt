#pragma once

#include "p5hrt/page_buffer.hpp"

#include <atomic>
#include <cstdint>

namespace p5hrt::stream {

// Historia circular de muestras de una fuente. Un productor, un consumidor.
//
// A diferencia de un anillo que se consume, aqui el consumidor lee las ultimas
// N muestras sin retirarlas: es lo que hace falta para ventanas deslizantes,
// donde ventanas consecutivas se solapan. El productor nunca se bloquea; cuando
// el buffer se llena sobrescribe la muestra mas antigua, que es la politica
// natural de una historia (perder lo viejo no importa).
//
// El riesgo es una lectura rota: que el productor sobrescriba parte de la
// ventana mientras el consumidor la copia, mezclando muestras de dos momentos.
// Se evita con un indice de escritura monotono validado al estilo seqlock: el
// consumidor copia y despues comprueba que el productor no lapo el rango
// copiado. Si lo lapo, la lectura se rechaza en vez de entregar basura.
//
// Es correcto con un unico productor y un unico consumidor. Con varios de
// cualquiera de los dos, no.
class SampleHistory {
public:
    // `capacity` se redondea a la potencia de dos mayor o igual. Debe dejar
    // holgura sobre el tamano de ventana que se vaya a leer: cuanta mas holgura,
    // menos lecturas rechazadas cuando el productor va rapido.
    SampleHistory(uint32_t feature_count, uint32_t capacity);

    uint32_t feature_count() const { return feature_count_; }
    uint32_t capacity() const { return capacity_; }

    // Cuantas muestras se han escrito en total desde el arranque. Crece de forma
    // monotona; el consumidor lo usa para saber cuantas ventanas nuevas hay.
    uint64_t total_appended() const { return write_index_.load(std::memory_order_acquire); }

    // Lado productor. No asigna, no bloquea. `features` apunta a feature_count()
    // valores.
    void append(uint64_t timestamp_ns, const float *features);

    // Lado consumidor. Copia las ultimas `count` muestras a out_features
    // (count * feature_count valores) y out_timestamps (count valores).
    //
    // Devuelve false si aun no hay `count` muestras, o si el productor lapo la
    // ventana durante la copia. En el segundo caso el que llama puede
    // reintentar: a ritmos de telemetria es rarisimo, pero debe manejarse.
    bool snapshot_last(uint32_t count, float *out_features, uint64_t *out_timestamps) const;

private:
    uint64_t *timestamps() const { return reinterpret_cast<uint64_t *>(timestamps_.data()); }
    float *features() const { return reinterpret_cast<float *>(features_.data()); }

    PageBuffer timestamps_; // uint64 x capacity
    PageBuffer features_;   // float  x capacity x feature_count
    std::atomic<uint64_t> write_index_{0};
    uint32_t feature_count_;
    uint32_t capacity_;
    uint32_t mask_;
};

} // namespace p5hrt::stream
