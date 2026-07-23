#include "p5hrt/stream/sample_history.hpp"

#include <atomic>

namespace p5hrt::stream {

namespace {

// Los datos de un seqlock los tocan a la vez productor y consumidor. Con
// accesos planos eso es una carrera de datos (UB formal en C++, aunque
// funcione en la practica). Marcarlos como atomicos relaxed lo hace correcto
// segun el modelo de memoria y limpio para ThreadSanitizer, y en ARM64 relaxed
// compila a la misma instruccion que un acceso plano: no cuesta nada. La
// consistencia la sigue garantizando la validacion del indice, no el orden de
// estos accesos, que es relaxed a proposito.
inline void store_relaxed(float &target, float value)
{
    std::atomic_ref<float>(target).store(value, std::memory_order_relaxed);
}
inline float load_relaxed(const float &source)
{
    return std::atomic_ref<float>(const_cast<float &>(source)).load(std::memory_order_relaxed);
}
inline void store_relaxed(uint64_t &target, uint64_t value)
{
    std::atomic_ref<uint64_t>(target).store(value, std::memory_order_relaxed);
}
inline uint64_t load_relaxed(const uint64_t &source)
{
    return std::atomic_ref<uint64_t>(const_cast<uint64_t &>(source)).load(std::memory_order_relaxed);
}

} // namespace

namespace {

uint32_t round_up_pow2(uint32_t value)
{
    uint32_t result = 1;
    while (result < value) {
        result <<= 1;
    }
    return result;
}

} // namespace

SampleHistory::SampleHistory(uint32_t feature_count, uint32_t capacity)
    : timestamps_(static_cast<size_t>(round_up_pow2(capacity)) * sizeof(uint64_t), true),
      features_(static_cast<size_t>(round_up_pow2(capacity)) * feature_count * sizeof(float), true),
      feature_count_(feature_count),
      capacity_(round_up_pow2(capacity)),
      mask_(round_up_pow2(capacity) - 1)
{
    // La historia se reserva y se pre-toca en el arranque: en regimen, append y
    // snapshot no provocan fallos de pagina.
    timestamps_.prefault();
    features_.prefault();
}

void SampleHistory::append(uint64_t timestamp_ns, const float *features_in)
{
    const uint64_t index = write_index_.load(std::memory_order_relaxed);
    const uint32_t pos = static_cast<uint32_t>(index) & mask_;

    store_relaxed(timestamps()[pos], timestamp_ns);
    float *slot = features() + static_cast<size_t>(pos) * feature_count_;
    for (uint32_t f = 0; f < feature_count_; ++f) {
        store_relaxed(slot[f], features_in[f]);
    }

    // release: el consumidor que vea este indice vera tambien la muestra.
    write_index_.store(index + 1, std::memory_order_release);
}

bool SampleHistory::snapshot_last(uint32_t count, float *out_features,
                                  uint64_t *out_timestamps) const
{
    if (count == 0 || count > capacity_) {
        return false;
    }

    // acquire: las lecturas de muestras que siguen no se reordenan antes de
    // esta carga, asi que ven el estado del buffer al menos hasta w0.
    const uint64_t w0 = write_index_.load(std::memory_order_acquire);
    if (w0 < count) {
        return false; // aun no hay suficientes muestras
    }

    const uint64_t start = w0 - count;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t pos = static_cast<uint32_t>(start + i) & mask_;
        out_timestamps[i] = load_relaxed(timestamps()[pos]);
        const float *slot = features() + static_cast<size_t>(pos) * feature_count_;
        float *dst = out_features + static_cast<size_t>(i) * feature_count_;
        for (uint32_t f = 0; f < feature_count_; ++f) {
            dst[f] = load_relaxed(slot[f]);
        }
    }

    // Un fence de adquisicion mantiene las copias de arriba por encima de la
    // relectura del indice: sin el, una lectura de muestra podria hundirse por
    // debajo de w1 y ver bytes ya sobrescritos sin que la validacion lo note.
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t w1 = write_index_.load(std::memory_order_relaxed);

    // El rango copiado es [w0-count, w0). El productor, ahora en w1, ha
    // sobrescrito [w1-capacity, w1). El rango sigue intacto solo si el productor
    // no ha entrado en el: w1 - w0 <= capacity - count. Si escribio mas que eso
    // durante la copia, la muestra mas antigua fue pisada y se rechaza.
    return (w1 - w0) <= (capacity_ - count);
}

} // namespace p5hrt::stream
