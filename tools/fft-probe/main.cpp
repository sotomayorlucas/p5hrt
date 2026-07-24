// fft-probe: corre la DFT-como-conv en el Hailo y lee el espectro.
//
// Prueba que la NPU -al 99.5% ociosa- calcula la FFT de las senales de
// telemetria de una sola pasada de convolucion (una DFT ES una conv: bases
// seno/coseno horneadas en los pesos). Dos modos:
//   --verify : inyecta senales de frecuencia conocida y confirma que el pico
//              del espectro que devuelve la NPU cae en el bin correcto.
//   --live   : captura telemetria real y pinta el espectro en vivo -las
//              periodicidades del sistema como lineas espectrales-.
//
// El modelo: entrada [64 timesteps x 16 features], salida 2*33 canales
// (33 cosenos + 33 senos) por feature. magnitud[k] = sqrt(cos_k^2 + sin_k^2).

#include "p5hrt/clock.hpp"
#include "p5hrt/hef_session.hpp"
#include "p5hrt/stream/telemetry.hpp"

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

using namespace p5hrt;

namespace {

constexpr uint32_t W = 64; // timesteps
constexpr uint32_t F = 16; // features
constexpr uint32_t BINS = W / 2 + 1; // 33
constexpr double SAMPLE_HZ = 10.0;   // cadencia de captura
const double kBinHz = SAMPLE_HZ / W; // 0.156 Hz por bin

// Cuantiza real -> uint8 con el qp del borde (hw = real/scale + zp).
uint8_t quantize(float value, const EdgeInfo &e)
{
    const float scale = e.qp_scale != 0.0F ? e.qp_scale : 1.0F;
    float hw = value / scale + e.qp_zp;
    hw = std::clamp(hw, 0.0F, 255.0F);
    return static_cast<uint8_t>(hw + 0.5F);
}
float dequantize(uint8_t hw, const EdgeInfo &e)
{
    return (static_cast<float>(hw) - e.qp_zp) * e.qp_scale;
}

// Corre una ventana [W*F] float por la NPU y devuelve la magnitud [BINS*F].
// Layout de entrada NHWC: index = t*F + f. Salida NHWC: index = f_pos*(2*BINS)+c.
bool run_spectrum(HefSession &s, const float *window, float *mag_out)
{
    const EdgeInfo &in = s.inputs()[0];
    const EdgeInfo &out = s.outputs()[0];
    uint8_t *ibuf = s.input_data(0, 0);
    for (uint32_t t = 0; t < W; ++t) {
        for (uint32_t f = 0; f < F; ++f) {
            ibuf[t * F + f] = quantize(window[t * F + f], in);
        }
    }
    if (s.configured().run(s.bindings(0), std::chrono::milliseconds(1000)) != HAILO_SUCCESS) {
        return false;
    }
    const uint8_t *obuf = s.output_data(0, 0);
    const uint32_t chan = 2 * BINS; // 66 canales por posicion de feature
    for (uint32_t f = 0; f < F; ++f) {
        for (uint32_t k = 0; k < BINS; ++k) {
            const float re = dequantize(obuf[f * chan + k], out);
            const float im = dequantize(obuf[f * chan + BINS + k], out);
            mag_out[k * F + f] = std::sqrt(re * re + im * im);
        }
    }
    return true;
}

int peak_bin(const float *mag, uint32_t feature)
{
    int best = 1;
    float bestv = -1.0F;
    for (uint32_t k = 1; k < BINS; ++k) { // ignorar DC (k=0)
        const float v = mag[k * F + feature];
        if (v > bestv) {
            bestv = v;
            best = static_cast<int>(k);
        }
    }
    return best;
}

int do_verify(HefSession &s)
{
    std::printf("== verificacion: senales de frecuencia conocida por la NPU\n");
    std::printf("   entrada %zux%zu, salida %zu canales, qp_out scale=%.4g zp=%.1f\n",
                static_cast<size_t>(W), static_cast<size_t>(F),
                s.outputs()[0].features ? static_cast<size_t>(s.outputs()[0].features) : 0,
                s.outputs()[0].qp_scale, s.outputs()[0].qp_zp);
    std::vector<float> win(W * F, 0.0F);
    std::vector<float> mag(BINS * F, 0.0F);
    int ok = 0, total = 0;
    const uint32_t feat = 5;
    for (double hz : {0.47, 1.09, 2.34, 3.13}) {
        const int expect = static_cast<int>(std::lround(hz / kBinHz));
        std::fill(win.begin(), win.end(), 0.0F);
        for (uint32_t t = 0; t < W; ++t) {
            win[t * F + feat] = static_cast<float>(
                0.5 + 0.4 * std::sin(2.0 * M_PI * hz * static_cast<double>(t) / SAMPLE_HZ));
        }
        if (!run_spectrum(s, win.data(), mag.data())) {
            std::printf("   (fallo la inferencia)\n");
            return 1;
        }
        const int got = peak_bin(mag.data(), feat);
        const bool hit = std::abs(got - expect) <= 1;
        std::printf("   %.2f Hz -> pico NPU en bin %d (%.2f Hz), esperado %d  %s\n", hz, got,
                    static_cast<double>(got) * kBinHz, expect, hit ? "OK" : "X");
        ok += hit ? 1 : 0;
        ++total;
    }
    std::printf("\n%d/%d correctos: la NPU calculo la FFT.\n", ok, total);
    return ok == total ? 0 : 1;
}

const char *bar(float frac)
{
    static const char *bars[] = {" ", "▁", "▂", "▃",
                                 "▄", "▅", "▆", "▇"};
    int i = static_cast<int>(std::clamp(frac, 0.0F, 1.0F) * 7.0F + 0.5F);
    return bars[i];
}

int do_live(HefSession &s, const std::string &feat_name)
{
    // Feature a graficar; por defecto la CPU ocupada.
    uint32_t feat = stream::kCpuBusyPct;
    for (uint32_t i = 0; i < F; ++i) {
        // (nombres no expuestos; se acepta un indice o se deja el de CPU)
    }
    if (!feat_name.empty()) {
        feat = static_cast<uint32_t>(std::atoi(feat_name.c_str())) % F;
    }

    stream::TelemetryReader reader;
    stream::TelemetrySnapshot prev{}, curr{};
    reader.read(prev);
    prev.timestamp_ns = monotonic_ns();

    std::vector<float> hist(W * F, 0.0F); // ventana deslizante [t*F+f]
    std::vector<float> mag(BINS * F, 0.0F);
    uint32_t filled = 0;
    std::printf("\033[2J");
    while (true) {
        timespec pause{0, 100000000}; // 100 ms -> 10 Hz
        nanosleep(&pause, nullptr);
        if (!reader.read(curr)) {
            continue;
        }
        curr.timestamp_ns = monotonic_ns();
        float feats[F];
        stream::compute_features(prev, curr, feats);
        prev = curr;
        // desplazar la ventana e insertar la muestra nueva al final
        std::memmove(hist.data(), hist.data() + F, (W - 1) * F * sizeof(float));
        for (uint32_t f = 0; f < F; ++f) {
            // normalizar a ~[0,1] con la misma escala del modelo de telemetria
            hist[(W - 1) * F + f] = feats[f];
        }
        if (filled < W) {
            ++filled;
            continue;
        }
        // normalizar la ventana a [0,1] por-feature (min-max de la ventana) para
        // que el espectro sea comparable independientemente de la unidad cruda.
        std::vector<float> win(W * F);
        for (uint32_t f = 0; f < F; ++f) {
            float lo = 1e30F, hi = -1e30F;
            for (uint32_t t = 0; t < W; ++t) {
                lo = std::min(lo, hist[t * F + f]);
                hi = std::max(hi, hist[t * F + f]);
            }
            const float span = hi - lo > 1e-6F ? hi - lo : 1.0F;
            for (uint32_t t = 0; t < W; ++t) {
                win[t * F + f] = (hist[t * F + f] - lo) / span;
            }
        }
        if (!run_spectrum(s, win.data(), mag.data())) {
            continue;
        }
        // pintar el espectro de la feature elegida (ignorando DC).
        float mx = 1e-6F;
        for (uint32_t k = 1; k < BINS; ++k) {
            mx = std::max(mx, mag[k * F + feat]);
        }
        std::printf("\033[H fft-probe  espectro en vivo de la feature %u (NPU)   0-5 Hz\n\n", feat);
        std::string line = "  ";
        for (uint32_t k = 1; k < BINS; ++k) {
            line += bar(mag[k * F + feat] / mx);
        }
        std::printf("%s\033[K\n", line.c_str());
        std::printf("  %-4.1f%*s%.1f Hz\033[K\n", kBinHz, static_cast<int>(BINS - 8), "", 5.0);
        std::printf("\n  (pico en %.2f Hz)\033[K\n", static_cast<double>(peak_bin(mag.data(), feat)) * kBinHz);
        std::fflush(stdout);
    }
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    std::string hef = "models/telemetry/fft_conv.hef";
    bool live = false;
    std::string feat;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--hef" && i + 1 < argc) {
            hef = argv[++i];
        } else if (a == "--live") {
            live = true;
        } else if (a == "--feature" && i + 1 < argc) {
            feat = argv[++i];
        } else if (a == "-h" || a == "--help") {
            std::printf("fft-probe --hef RUTA [--verify | --live [--feature N]]\n");
            return 0;
        }
    }

    SessionOptions opt;
    opt.hef_path = hef;
    opt.slots = 1;
    // Compartir la VDevice con el daemon en marcha (mismo group_id + scheduler):
    // el espectro corre en la MISMA NPU que HomePulse, aprovechando su ociosidad.
    // --solo usa una VDevice propia (solo si el daemon no esta corriendo).
    opt.vdevice_group_id = "p5hrt-mm";
    opt.use_scheduler = true;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--solo") {
            opt.vdevice_group_id.clear();
            opt.use_scheduler = false;
        }
    }
    std::string error;
    auto s = HefSession::create(opt, error);
    if (!s) {
        std::fprintf(stderr, "fft-probe: no se pudo cargar %s: %s\n", hef.c_str(), error.c_str());
        return 1;
    }
    return live ? do_live(*s, feat) : do_verify(*s);
}
