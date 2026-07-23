#pragma once

#include <cstddef>
#include <cstdint>

// Kernels de preprocesamiento, versión escalar de referencia.
//
// "Primero la versión escalar correcta." Estos kernels son la referencia contra
// la que se validará cualquier versión NEON: la NEON deberá dar el mismo
// resultado bit a bit (para operaciones enteras y de cuantización) o dentro de
// una tolerancia explícita. Por eso viven detrás de firmas estables y sin
// estado: una NEON puede sustituir la implementación sin cambiar la interfaz.
namespace p5hrt::preprocess {

// Clamp por elemento a [lo, hi].
void clamp_f32(const float *in, float *out, size_t n, float lo, float hi);

// Afín por columna sobre una matriz rows x cols en orden fila-mayor:
//   out[r][c] = (in[r][c] - offset[c]) * scale[c]
// offset y scale tienen `cols` valores. Es la normalización por feature: cada
// columna de la ventana es una feature con su propia escala.
void normalize_affine_f32(const float *in, float *out, size_t rows, size_t cols,
                          const float *offset, const float *scale);

// Transpone una matriz rows x cols a cols x rows, ambas fila-mayor. Sirve para
// pasar de ventana [muestra][feature] a [feature][muestra] cuando el modelo
// espera ese orden.
void transpose_f32(const float *in, float *out, size_t rows, size_t cols);

// Histograma de n valores en num_bins cubos uniformes sobre [lo, hi). Los
// valores por debajo de lo caen en el primer cubo y los de hi o más en el
// último. `bins` se pone a cero al empezar.
void histogram_f32(const float *in, size_t n, uint32_t *bins, size_t num_bins, float lo, float hi);

// Cuantiza un valor real a uint8 con la fórmula exacta de HailoRT:
//   clip a [lo, hi], luego bankers_round(clipped / scale + zero_point).
// Redondeo a par más cercano (rintf en modo por defecto), como HailoRT en ARM.
// El resultado, tras el clip en el dominio real, cae en [0, 255].
uint8_t quantize_u8(float value, float scale, float zero_point, float lo, float hi);

void quantize_u8_buffer(const float *in, uint8_t *out, size_t n, float scale, float zero_point,
                        float lo, float hi);

} // namespace p5hrt::preprocess
