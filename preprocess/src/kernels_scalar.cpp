#include "p5hrt/preprocess/kernels.hpp"

#include <cmath>
#include <cstring>

namespace p5hrt::preprocess {

namespace {

inline float clip(float value, float lo, float hi)
{
    if (value < lo) {
        return lo;
    }
    if (value > hi) {
        return hi;
    }
    return value;
}

} // namespace

void clamp_f32(const float *in, float *out, size_t n, float lo, float hi)
{
    for (size_t i = 0; i < n; ++i) {
        out[i] = clip(in[i], lo, hi);
    }
}

void normalize_affine_f32(const float *in, float *out, size_t rows, size_t cols,
                          const float *offset, const float *scale)
{
    for (size_t r = 0; r < rows; ++r) {
        const float *in_row = in + r * cols;
        float *out_row = out + r * cols;
        for (size_t c = 0; c < cols; ++c) {
            out_row[c] = (in_row[c] - offset[c]) * scale[c];
        }
    }
}

void transpose_f32(const float *in, float *out, size_t rows, size_t cols)
{
    for (size_t r = 0; r < rows; ++r) {
        for (size_t c = 0; c < cols; ++c) {
            out[c * rows + r] = in[r * cols + c];
        }
    }
}

void histogram_f32(const float *in, size_t n, uint32_t *bins, size_t num_bins, float lo, float hi)
{
    std::memset(bins, 0, num_bins * sizeof(uint32_t));
    if (num_bins == 0 || hi <= lo) {
        return;
    }
    const float inv_width = static_cast<float>(num_bins) / (hi - lo);
    for (size_t i = 0; i < n; ++i) {
        const float position = (in[i] - lo) * inv_width;
        // Valores fuera de rango se recogen en los cubos extremos en vez de
        // perderse: una ráfaga por encima de hi es información, no ruido.
        size_t bin;
        if (position < 0.0F) {
            bin = 0;
        } else {
            bin = static_cast<size_t>(position);
            if (bin >= num_bins) {
                bin = num_bins - 1;
            }
        }
        ++bins[bin];
    }
}

uint8_t quantize_u8(float value, float scale, float zero_point, float lo, float hi)
{
    const float clipped = clip(value, lo, hi);
    // rintf en modo por defecto (a par más cercano), igual que HailoRT en ARM.
    const float quantized = std::rintf(clipped / scale + zero_point);
    // Tras el clip en el dominio real la salida ya cae en [0,255]; el clamp
    // final es un cinturón de seguridad ante parámetros mal calibrados.
    if (quantized <= 0.0F) {
        return 0;
    }
    if (quantized >= 255.0F) {
        return 255;
    }
    return static_cast<uint8_t>(quantized);
}

void quantize_u8_buffer(const float *in, uint8_t *out, size_t n, float scale, float zero_point,
                        float lo, float hi)
{
    for (size_t i = 0; i < n; ++i) {
        out[i] = quantize_u8(in[i], scale, zero_point, lo, hi);
    }
}

} // namespace p5hrt::preprocess
