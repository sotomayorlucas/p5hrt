#include "p5hrt/bench/preprocessor.hpp"

namespace p5hrt::bench {

namespace {

inline uint8_t transform(uint8_t value)
{
    // Escala y desplazamiento en aritmetica entera, saturando. El resultado no
    // interesa; interesa que el compilador no pueda eliminar el bucle y que
    // cada byte se lea y se escriba una vez por pasada.
    const int32_t scaled = (static_cast<int32_t>(value) * 3 + 7) >> 2;
    return static_cast<uint8_t>(scaled > 255 ? 255 : scaled);
}

} // namespace

void ScalarPreprocessor::run(const uint8_t *source, uint8_t *destination, size_t size)
{
    if (passes_ == 0) {
        return;
    }
    for (size_t offset = 0; offset < size; ++offset) {
        destination[offset] = transform(source[offset]);
    }
    for (size_t pass = 1; pass < passes_; ++pass) {
        for (size_t offset = 0; offset < size; ++offset) {
            destination[offset] = transform(destination[offset]);
        }
    }
}

} // namespace p5hrt::bench
