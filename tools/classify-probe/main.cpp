// classify-probe: valida un HEF clasificador de telemetria en la NPU contra un
// dataset etiquetado .p5ds. Corre cada ventana por el Hailo, hace argmax de la
// salida cuantizada y la compara con la etiqueta. Sirve para confirmar que una
// ganancia de precision medida en el ONNX de host -p.ej. el injerto espectral
// tiempo+frecuencia- SOBREVIVE a la cuantizacion int8 en silicio real.
//
// La forma (W x F, clases) se lee del propio HEF, asi que sirve para el
// clasificador base y el dual sin recompilar.

#include "p5hrt/hef_session.hpp"
#include "p5hrt/persist/dataset.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

using namespace p5hrt;

namespace {

constexpr uint32_t F = 16;

// Escala por feature (= config.FEATURE_SCALE / telemetry_model.hpp kFeatureScale).
constexpr std::array<float, F> SCALE = {
    1.0F / 100.0F,       1.0F / 100.0F,       1.0F / 100.0F,      1.0F / 100.0F,
    1.0F / 8.0F,         1.0F / 100.0F,       1.0F / 100000000.0F, 1.0F / 100000000.0F,
    1.0F / 100000000.0F, 1.0F / 100000000.0F, 1.0F / 1000.0F,     1.0F / 500.0F,
    1.0F / 100000.0F,    1.0F / 16.0F,        1.0F / 2000.0F,     1.0F / 100.0F,
};

uint8_t quantize(float v, const EdgeInfo &e)
{
    const float scale = e.qp_scale != 0.0F ? e.qp_scale : 1.0F;
    float hw = v / scale + e.qp_zp;
    hw = std::clamp(hw, 0.0F, 255.0F);
    return static_cast<uint8_t>(hw + 0.5F);
}
float dequantize(uint8_t hw, const EdgeInfo &e)
{
    return (static_cast<float>(hw) - e.qp_zp) * e.qp_scale;
}

} // namespace

int main(int argc, char **argv)
{
    std::string hef = "models/telemetry/telemetry_dual.hef";
    std::string dspath = "models/telemetry/periodic.p5ds";
    uint64_t limit = 4000;
    bool solo = false;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--hef" && i + 1 < argc) {
            hef = argv[++i];
        } else if (a == "--dataset" && i + 1 < argc) {
            dspath = argv[++i];
        } else if (a == "--limit" && i + 1 < argc) {
            limit = std::strtoull(argv[++i], nullptr, 10);
        } else if (a == "--solo") {
            solo = true;
        } else if (a == "-h" || a == "--help") {
            std::printf("classify-probe --hef H --dataset D.p5ds [--limit N] [--solo]\n");
            return 0;
        }
    }

    std::string error;
    auto ds = persist::Dataset::open_read(dspath, error);
    if (!ds) {
        std::fprintf(stderr, "classify-probe: no se pudo abrir %s: %s\n", dspath.c_str(),
                     error.c_str());
        return 1;
    }

    SessionOptions opt;
    opt.hef_path = hef;
    opt.slots = 1;
    opt.vdevice_group_id = "p5hrt-mm";
    opt.use_scheduler = true;
    if (solo) {
        opt.vdevice_group_id.clear();
        opt.use_scheduler = false;
    }
    auto s = HefSession::create(opt, error);
    if (!s) {
        std::fprintf(stderr, "classify-probe: no se pudo cargar %s: %s\n", hef.c_str(),
                     error.c_str());
        return 1;
    }

    const uint32_t W = s->inputs()[0].height;
    const uint32_t Fin = s->inputs()[0].width;
    const uint32_t classes = s->outputs()[0].features;
    if (Fin != F || ds->feature_count() != F || ds->window_samples() != W) {
        std::fprintf(stderr, "classify-probe: forma incompatible (HEF %ux%u/%u, ds %ux%u)\n", W,
                     Fin, classes, ds->window_samples(), ds->feature_count());
        return 1;
    }
    const EdgeInfo &in = s->inputs()[0];
    const EdgeInfo &out = s->outputs()[0];

    std::printf("== classify-probe: %s sobre %s\n", hef.c_str(), dspath.c_str());
    std::printf("   HEF %ux%u -> %u clases; dataset %llu ventanas (evaluando %llu)\n", W, F, classes,
                static_cast<unsigned long long>(ds->count()),
                static_cast<unsigned long long>(std::min<uint64_t>(limit, ds->count())));

    std::vector<float> win(static_cast<size_t>(W) * F);
    std::vector<uint32_t> conf(static_cast<size_t>(classes) * classes, 0);
    uint64_t n = std::min<uint64_t>(limit, ds->count());
    uint64_t correct = 0;
    for (uint64_t idx = 0; idx < n; ++idx) {
        uint32_t label = 0;
        if (!ds->read(idx, label, win.data())) {
            break;
        }
        uint8_t *ibuf = s->input_data(0, 0);
        for (uint32_t t = 0; t < W; ++t) {
            for (uint32_t f = 0; f < F; ++f) {
                const float norm = std::clamp(win[t * F + f] * SCALE[f], 0.0F, 1.0F);
                ibuf[t * F + f] = quantize(norm, in);
            }
        }
        if (s->configured().run(s->bindings(0), std::chrono::milliseconds(1000)) != HAILO_SUCCESS) {
            std::fprintf(stderr, "   (fallo la inferencia en %llu)\n",
                         static_cast<unsigned long long>(idx));
            return 1;
        }
        const uint8_t *obuf = s->output_data(0, 0);
        uint32_t best = 0;
        float bestv = -1e30F;
        for (uint32_t c = 0; c < classes; ++c) {
            const float v = dequantize(obuf[c], out);
            if (v > bestv) {
                bestv = v;
                best = c;
            }
        }
        if (label < classes) {
            conf[label * classes + best]++;
            correct += (best == label) ? 1 : 0;
        }
    }

    std::printf("\n   precision en la NPU: %.1f%% (%llu/%llu)\n",
                100.0 * static_cast<double>(correct) / static_cast<double>(std::max<uint64_t>(n, 1)),
                static_cast<unsigned long long>(correct), static_cast<unsigned long long>(n));
    // Foco en el par degenerado descarga(2) / transferencia(4).
    if (classes >= 5) {
        auto cell = [&](uint32_t a, uint32_t b) { return conf[a * classes + b]; };
        std::printf("   par degenerado (mismo nivel, distinta cadencia):\n");
        std::printf("     descarga      -> descarga %u / transferencia %u\n", cell(2, 2), cell(2, 4));
        std::printf("     transferencia -> transferencia %u / descarga %u\n", cell(4, 4), cell(4, 2));
    }
    return 0;
}
