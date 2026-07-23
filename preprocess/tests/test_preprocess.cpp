// Pruebas de los kernels de preprocesamiento.
//
// La cuantización se valida contra la implementación real de HailoRT, no contra
// una copia de su fórmula: si el modelo se compiló esperando la cuantización de
// HailoRT, mi tensor de entrada tiene que coincidir con ella byte a byte. El
// resto son correctitud directa y la equivalencia fusionado-vs-referencia, que
// es el hueco donde entrará la validación de NEON.

#include "p5hrt/preprocess/kernels.hpp"
#include "p5hrt/preprocess/window_quantizer.hpp"
#include "p5hrt/resource_usage.hpp"
#include "p5hrt/tensor_hash.hpp"

#include <hailo/hailort.h>
#include <hailo/quantization.hpp>

#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("  FALLO %s:%d  %s\n", __FILE__, __LINE__, #condition);                    \
        }                                                                                          \
    } while (false)

void section(const char *name) { std::printf("\n== %s\n", name); }

using namespace p5hrt;
using namespace p5hrt::preprocess;

void test_clamp()
{
    section("clamp");
    const float in[6] = {-5.0F, 0.0F, 0.5F, 1.0F, 2.0F, 100.0F};
    float out[6];
    clamp_f32(in, out, 6, 0.0F, 1.0F);
    CHECK(out[0] == 0.0F);
    CHECK(out[1] == 0.0F);
    CHECK(out[2] == 0.5F);
    CHECK(out[3] == 1.0F);
    CHECK(out[4] == 1.0F);
    CHECK(out[5] == 1.0F);
}

void test_normalize()
{
    section("normalización afín por feature");
    // 2 muestras x 3 features.
    const float in[6] = {10.0F, 100.0F, 1000.0F, 20.0F, 200.0F, 2000.0F};
    const float offset[3] = {10.0F, 100.0F, 1000.0F};
    const float scale[3] = {0.1F, 0.01F, 0.001F};
    float out[6];
    normalize_affine_f32(in, out, 2, 3, offset, scale);
    // Primera muestra queda en el origen; segunda, escalada.
    CHECK(out[0] == 0.0F);
    CHECK(out[1] == 0.0F);
    CHECK(out[2] == 0.0F);
    CHECK(out[3] == (20.0F - 10.0F) * 0.1F);
    CHECK(out[4] == (200.0F - 100.0F) * 0.01F);
    CHECK(out[5] == (2000.0F - 1000.0F) * 0.001F);
}

void test_transpose()
{
    section("transposición");
    // 2 x 3 -> 3 x 2.
    const float in[6] = {1, 2, 3, 4, 5, 6};
    float out[6];
    transpose_f32(in, out, 2, 3);
    const float expected[6] = {1, 4, 2, 5, 3, 6};
    for (int i = 0; i < 6; ++i) {
        CHECK(out[i] == expected[i]);
    }
}

void test_histogram()
{
    section("histograma con recogida de extremos");
    const float in[8] = {-1.0F, 0.0F, 0.1F, 0.2F, 0.55F, 0.9F, 1.0F, 5.0F};
    uint32_t bins[4];
    histogram_f32(in, 8, bins, 4, 0.0F, 1.0F); // cubos [0,.25) [.25,.5) [.5,.75) [.75,1)
    // -1 y 0,0.1,0.2 -> cubo 0 (el -1 se recoge en el primero): 4
    // nada en [.25,.5): 0
    // 0.55 -> cubo 2: 1
    // 0.9, 1.0, 5.0 -> cubo 3 (1.0 y 5.0 por encima de hi al último): 3
    CHECK(bins[0] == 4);
    CHECK(bins[1] == 0);
    CHECK(bins[2] == 1);
    CHECK(bins[3] == 3);
    uint32_t total = bins[0] + bins[1] + bins[2] + bins[3];
    CHECK(total == 8); // no se pierde ninguna muestra
}

void test_bankers_rounding()
{
    section("cuantización con redondeo a par");
    // scale=1, zp=0, rango amplio: quantize_u8 = rintf(x).
    CHECK(quantize_u8(2.5F, 1.0F, 0.0F, -1000.0F, 1000.0F) == 2); // par
    CHECK(quantize_u8(3.5F, 1.0F, 0.0F, -1000.0F, 1000.0F) == 4); // par
    CHECK(quantize_u8(0.5F, 1.0F, 0.0F, -1000.0F, 1000.0F) == 0); // par
    CHECK(quantize_u8(1.5F, 1.0F, 0.0F, -1000.0F, 1000.0F) == 2); // par
    CHECK(quantize_u8(2.4F, 1.0F, 0.0F, -1000.0F, 1000.0F) == 2);
    CHECK(quantize_u8(2.6F, 1.0F, 0.0F, -1000.0F, 1000.0F) == 3);
    // Saturación.
    CHECK(quantize_u8(-10.0F, 1.0F, 0.0F, -1000.0F, 1000.0F) == 0);
    CHECK(quantize_u8(10000.0F, 1.0F, 0.0F, -1000.0F, 1000.0F) == 255);
}

void test_quantize_matches_hailort()
{
    section("cuantización idéntica a HailoRT byte a byte");

    // Parametrizaciones de cuantización de entrada NO identidad. Se excluye la
    // identidad (scale=1, zp=0) a propósito: en ese régimen HailoRT toma un
    // atajo (is_identity_qp) que se salta el clip y deja desbordar el uint8, y
    // además significa "la entrada ya es uint8, no hay nada que cuantizar", así
    // que este cuantizador no se usaría. Para cuantización real coincidimos.
    struct Case {
        float scale;
        float zp;
        float lo;
        float hi;
    };
    const Case cases[] = {
        {0.5F, 128.0F, -64.0F, 63.5F},
        {2.0F, 10.0F, -20.0F, 490.0F},
        {0.0392157F, 0.0F, 0.0F, 10.0F}, // ~1/25.5, típico de imágenes normalizadas
        {1.0F, 5.0F, -5.0F, 250.0F},     // scale identidad pero zp no: no es fast-path
    };

    uint64_t mismatches = 0;
    uint64_t compared = 0;
    for (const Case &c : cases) {
        hailo_quant_info_t info{};
        info.qp_scale = c.scale;
        info.qp_zp = c.zp;
        info.limvals_min = c.lo;
        info.limvals_max = c.hi;

        // Barrido de valores reales, incluidos los medios exactos donde el
        // redondeo importa. Se cuantiza el barrido completo con la API pública
        // de HailoRT (quantize_input_buffer) y con la mía, y se comparan.
        std::vector<float> values;
        for (int step = -2000; step <= 2000; ++step) {
            values.push_back(static_cast<float>(step) * 0.25F);
        }
        std::vector<uint8_t> mine(values.size());
        std::vector<uint8_t> theirs(values.size());
        for (size_t i = 0; i < values.size(); ++i) {
            mine[i] = quantize_u8(values[i], c.scale, c.zp, c.lo, c.hi);
        }
        // quantize_input_buffer sobrescribe la entrada si comparte buffer; se le
        // pasa una copia para no tocar `values`.
        std::vector<float> copy = values;
        hailort::Quantization::quantize_input_buffer<float, uint8_t>(
            copy.data(), theirs.data(), static_cast<uint32_t>(copy.size()), info);
        for (size_t i = 0; i < values.size(); ++i) {
            ++compared;
            if (mine[i] != theirs[i]) {
                ++mismatches;
                if (mismatches <= 5) {
                    std::printf("  discrepa en %.3f: mio=%u hailo=%u (scale=%.4f zp=%.1f)\n",
                                values[i], mine[i], theirs[i], c.scale, c.zp);
                }
            }
        }
    }
    std::printf("  %llu comparaciones, %llu discrepancias\n",
                static_cast<unsigned long long>(compared),
                static_cast<unsigned long long>(mismatches));
    CHECK(mismatches == 0);
}

void test_fused_equals_reference()
{
    section("cuantizador de ventana: fusionado == referencia");

    constexpr uint32_t kFeatures = 12;
    constexpr uint32_t kRows = 40;

    QuantizeParams quant;
    quant.qp_scale = 0.5F;
    quant.qp_zp = 20.0F;
    quant.limvals_min = -10.0F;
    quant.limvals_max = 117.0F;

    WindowQuantizer q(kFeatures, quant);

    // Normalización por feature con escalas dispares, como en telemetría.
    std::vector<float> offset(kFeatures);
    std::vector<float> scale(kFeatures);
    for (uint32_t c = 0; c < kFeatures; ++c) {
        offset[c] = static_cast<float>(c) * 3.0F;
        scale[c] = 0.05F + 0.01F * static_cast<float>(c);
    }
    q.set_normalization(offset.data(), scale.data());

    // Ventana pseudoaleatoria determinista.
    std::vector<float> window(static_cast<size_t>(kRows) * kFeatures);
    std::vector<uint8_t> seed_bytes(window.size() * sizeof(float));
    fill_deterministic(seed_bytes.data(), seed_bytes.size(), 0xC0FFEE);
    for (size_t i = 0; i < window.size(); ++i) {
        uint32_t bits = 0;
        for (int b = 0; b < 4; ++b) {
            bits |= static_cast<uint32_t>(seed_bytes[i * 4 + b]) << (b * 8);
        }
        // Mapear a un rango de telemetría amplio pero acotado.
        window[i] = static_cast<float>(bits % 100000) * 0.01F;
    }

    std::vector<uint8_t> fused(window.size());
    std::vector<uint8_t> reference(window.size());
    q.quantize(window.data(), fused.data(), kRows);
    q.quantize_reference(window.data(), reference.data(), kRows);

    uint64_t diffs = 0;
    for (size_t i = 0; i < window.size(); ++i) {
        if (fused[i] != reference[i]) {
            ++diffs;
        }
    }
    std::printf("  %zu elementos, %llu diferencias fusionado/referencia\n", window.size(),
                static_cast<unsigned long long>(diffs));
    CHECK(diffs == 0);
}

void test_no_allocation()
{
    section("cuantizador de ventana: sin asignaciones en el camino fusionado");

    constexpr uint32_t kFeatures = 16;
    constexpr uint32_t kRows = 64;
    QuantizeParams quant;
    quant.qp_scale = 1.0F;
    WindowQuantizer q(kFeatures, quant);

    std::vector<float> window(static_cast<size_t>(kRows) * kFeatures, 42.0F);
    std::vector<uint8_t> out(window.size());

    q.quantize(window.data(), out.data(), kRows); // calentamiento

    const ResourceUsage before = sample_resource_usage();
    for (int i = 0; i < 10000; ++i) {
        q.quantize(window.data(), out.data(), kRows);
    }
    const ResourceUsage delta = sample_resource_usage() - before;
    std::printf("  delta heap=%lld bytes tras 10000 cuantizaciones\n",
                static_cast<long long>(delta.heap_bytes));
    CHECK(delta.heap_bytes == 0);
}

} // namespace

int main()
{
    test_clamp();
    test_normalize();
    test_transpose();
    test_histogram();
    test_bankers_rounding();
    test_quantize_matches_hailort();
    test_fused_equals_reference();
    test_no_allocation();

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
