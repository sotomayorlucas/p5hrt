#pragma once

#include <cstddef>
#include <cstdint>

namespace p5hrt {

// Relleno determinista de un tensor y huella de su contenido.
//
// Una sola definicion compartida entre la ejecucion directa (HefSession) y el
// cliente del daemon. Es lo que hace legitima la comparacion de MVP 1: si
// ambos caminos rellenan la entrada con estos mismos bytes y resumen la salida
// con esta misma funcion, dos huellas iguales significan resultados iguales, no
// dos implementaciones que casualmente coinciden.

inline constexpr uint64_t kFnvOffsetBasis = 1469598103934665603ULL;
inline constexpr uint64_t kFnvPrime = 1099511628211ULL;

// xorshift64*. Determinista, sin estado global y sin dependencia de plataforma.
void fill_deterministic(uint8_t *data, size_t size, uint64_t seed);

// FNV-1a acumulable: se encadena sobre varios buffers pasando el hash previo.
uint64_t fnv1a(const uint8_t *data, size_t size, uint64_t hash = kFnvOffsetBasis);

} // namespace p5hrt
