#include "p5hrt/preprocess/window_quantizer.hpp"

#include "p5hrt/preprocess/kernels.hpp"

namespace p5hrt::preprocess {

WindowQuantizer::WindowQuantizer(uint32_t feature_count, const QuantizeParams &quant)
    : feature_count_(feature_count), quant_(quant), offset_(feature_count, 0.0F),
      scale_(feature_count, 1.0F)
{
}

void WindowQuantizer::set_normalization(const float *offset, const float *scale)
{
    for (uint32_t c = 0; c < feature_count_; ++c) {
        offset_[c] = offset[c];
        scale_[c] = scale[c];
    }
}

void WindowQuantizer::quantize(const float *window, uint8_t *out, uint32_t rows) const
{
    const float qp_scale = quant_.qp_scale;
    const float qp_zp = quant_.qp_zp;
    const float lo = quant_.limvals_min;
    const float hi = quant_.limvals_max;

    for (uint32_t r = 0; r < rows; ++r) {
        const float *in_row = window + static_cast<size_t>(r) * feature_count_;
        uint8_t *out_row = out + static_cast<size_t>(r) * feature_count_;
        for (uint32_t c = 0; c < feature_count_; ++c) {
            const float normalized = (in_row[c] - offset_[c]) * scale_[c];
            out_row[c] = quantize_u8(normalized, qp_scale, qp_zp, lo, hi);
        }
    }
}

void WindowQuantizer::quantize_reference(const float *window, uint8_t *out, uint32_t rows)
{
    const size_t total = static_cast<size_t>(rows) * feature_count_;
    scratch_.resize(total);
    // Normalizar toda la ventana y después cuantizar todo el buffer. El clip lo
    // hace quantize_u8 dentro, igual que en el fusionado, así que el resultado
    // debe ser idéntico.
    normalize_affine_f32(window, scratch_.data(), rows, feature_count_, offset_.data(),
                         scale_.data());
    quantize_u8_buffer(scratch_.data(), out, total, quant_.qp_scale, quant_.qp_zp,
                       quant_.limvals_min, quant_.limvals_max);
}

} // namespace p5hrt::preprocess
