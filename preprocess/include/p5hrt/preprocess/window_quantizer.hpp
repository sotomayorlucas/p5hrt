#pragma once

#include "p5hrt/page_buffer.hpp"

#include <cstdint>
#include <vector>

namespace p5hrt::preprocess {

// Parámetros de cuantización del tensor de entrada, tomados del HEF.
struct QuantizeParams {
    float qp_scale = 1.0F;
    float qp_zp = 0.0F;
    // Límites en el dominio real del modelo (post-normalización). Vienen del
    // HEF; por defecto, todo el rango que un uint8 puede representar.
    float limvals_min = 0.0F;
    float limvals_max = 255.0F;
};

// Convierte una ventana float [muestra][feature] en la entrada uint8 del modelo,
// en una sola pasada: normaliza cada feature con su escala de entrenamiento,
// clipea al rango del modelo y cuantiza con la fórmula del HEF.
//
// La versión fusionada (quantize) hace las tres cosas por elemento en un solo
// recorrido lineal, que es el patrón de acceso que MVP 0 midió como el coste
// real. La versión de referencia (quantize_reference) las hace por separado con
// los kernels sueltos. Deben coincidir bit a bit: es la prueba de que el fusio-
// nado no cambia el resultado, y el hueco donde entrará la validación de NEON.
class WindowQuantizer {
public:
    WindowQuantizer(uint32_t feature_count, const QuantizeParams &quant);

    uint32_t feature_count() const { return feature_count_; }

    // Normalización por feature: out = (x - offset[c]) * scale[c]. Cada arreglo
    // tiene feature_count valores. Por defecto identidad (offset 0, scale 1).
    void set_normalization(const float *offset, const float *scale);

    // in: rows * feature_count floats. out: rows * feature_count uint8.
    void quantize(const float *window, uint8_t *out, uint32_t rows) const;

    // Camino de referencia por kernels separados. Usa un buffer de scratch
    // propio, así que no es apto para el camino crítico; existe para validar.
    void quantize_reference(const float *window, uint8_t *out, uint32_t rows);

private:
    uint32_t feature_count_;
    QuantizeParams quant_;
    std::vector<float> offset_;
    std::vector<float> scale_;
    std::vector<float> scratch_; // solo para quantize_reference
};

} // namespace p5hrt::preprocess
