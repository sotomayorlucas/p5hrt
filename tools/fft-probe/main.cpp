// fft-probe: corre la DFT-como-conv en el Hailo y lee el espectro.
//
// Prueba que la NPU -al 99.5% ociosa- calcula la FFT de las senales de
// telemetria de una sola pasada de convolucion (una DFT ES una conv: bases
// seno/coseno horneadas en los pesos). Modos:
//   --verify : inyecta senales en bins conocidos y confirma que el pico del
//              espectro que devuelve la NPU cae donde debe.
//   --cron   : inyecta cron+GC juntos (baja frecuencia) y confirma que la NPU
//              resuelve AMBOS picos -deteccion de tareas de fondo en silicio-.
//   --live   : captura telemetria real y pinta el espectro en vivo.
//
// La forma (W timesteps, F features, BINS) se lee del propio HEF, asi que el
// mismo binario sirve para la ventana corta (64) del clasificador y la larga
// (512) de deteccion de cron/GC.

#include "p5hrt/clock.hpp"
#include "p5hrt/hef_session.hpp"
#include "p5hrt/stream/telemetry.hpp"

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace p5hrt;

namespace {

constexpr double SAMPLE_HZ = 10.0; // cadencia de captura

// Forma leida del HEF: W timesteps x F features -> 2*BINS canales (re/im).
struct Shape {
    uint32_t W = 0;
    uint32_t F = 0;
    uint32_t BINS = 0;
    double binHz = 0.0;
};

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
// Layout NHWC: entrada index = t*F + f; salida index = f*(2*BINS) + c.
bool run_spectrum(HefSession &s, const Shape &sh, const float *window, float *mag_out)
{
    const EdgeInfo &in = s.inputs()[0];
    const EdgeInfo &out = s.outputs()[0];
    uint8_t *ibuf = s.input_data(0, 0);
    for (uint32_t t = 0; t < sh.W; ++t) {
        for (uint32_t f = 0; f < sh.F; ++f) {
            ibuf[t * sh.F + f] = quantize(window[t * sh.F + f], in);
        }
    }
    if (s.configured().run(s.bindings(0), std::chrono::milliseconds(1000)) != HAILO_SUCCESS) {
        return false;
    }
    const uint8_t *obuf = s.output_data(0, 0);
    const uint32_t chan = 2 * sh.BINS;
    for (uint32_t f = 0; f < sh.F; ++f) {
        for (uint32_t k = 0; k < sh.BINS; ++k) {
            const float re = dequantize(obuf[f * chan + k], out);
            const float im = dequantize(obuf[f * chan + sh.BINS + k], out);
            mag_out[k * sh.F + f] = std::sqrt(re * re + im * im);
        }
    }
    return true;
}

int peak_bin(const float *mag, uint32_t feature, const Shape &sh)
{
    int best = 1;
    float bestv = -1.0F;
    for (uint32_t k = 1; k < sh.BINS; ++k) { // ignorar DC (k=0)
        const float v = mag[k * sh.F + feature];
        if (v > bestv) {
            bestv = v;
            best = static_cast<int>(k);
        }
    }
    return best;
}

int do_verify(HefSession &s, const Shape &sh)
{
    std::printf("== verificacion: senales en bins conocidos por la NPU\n");
    std::printf("   entrada %ux%u, %u bins, resolucion %.4f Hz/bin (ventana %.1f s)\n",
                sh.W, sh.F, sh.BINS, sh.binHz, sh.W / SAMPLE_HZ);
    std::printf("   frame in=%zu bytes, out=%zu bytes\n", s.input_bytes_per_frame(),
                s.output_bytes_per_frame());
    std::vector<float> win(sh.W * sh.F, 0.0F);
    std::vector<float> mag(sh.BINS * sh.F, 0.0F);
    int ok = 0, total = 0;
    const uint32_t feat = 5;
    for (uint32_t expect : {2U, 4U, 8U, 16U}) {
        if (expect >= sh.BINS - 1) {
            continue;
        }
        const double hz = expect * sh.binHz;
        std::fill(win.begin(), win.end(), 0.0F);
        for (uint32_t t = 0; t < sh.W; ++t) {
            win[t * sh.F + feat] = static_cast<float>(
                0.5 + 0.4 * std::sin(2.0 * M_PI * hz * static_cast<double>(t) / SAMPLE_HZ));
        }
        if (!run_spectrum(s, sh, win.data(), mag.data())) {
            std::printf("   (fallo la inferencia)\n");
            return 1;
        }
        const int got = peak_bin(mag.data(), feat, sh);
        const bool hit = std::abs(got - static_cast<int>(expect)) <= 1;
        std::printf("   %.3f Hz -> pico NPU en bin %d (%.3f Hz), esperado %u  %s\n", hz, got,
                    static_cast<double>(got) * sh.binHz, expect, hit ? "OK" : "X");
        ok += hit ? 1 : 0;
        ++total;
    }
    std::printf("\n%d/%d correctos: la NPU calculo la FFT.\n", ok, total);
    return ok == total ? 0 : 1;
}

// Inyecta cron (0.033 Hz) + GC (0.083 Hz) juntos, enterrados en ruido, y confirma
// que la NPU resuelve AMBOS picos en su banda de baja frecuencia. Es la prueba en
// silicio del desbloqueo D: la Pi "oye" tareas de fondo periodicas.
int do_cron(HefSession &s, const Shape &sh)
{
    const double cron_hz = 0.033, gc_hz = 0.083;
    const int cb = static_cast<int>(std::lround(cron_hz / sh.binHz));
    const int gb = static_cast<int>(std::lround(gc_hz / sh.binHz));
    std::printf("== deteccion de cron/GC en la NPU (ventana %.1f s, %.4f Hz/bin)\n",
                sh.W / SAMPLE_HZ, sh.binHz);
    if (sh.binHz > 0.05) {
        std::printf("   AVISO: ventana corta (%u); primer bin %.3f Hz no resuelve cron/GC.\n",
                    sh.W, sh.binHz);
    }
    std::printf("   cron %.3f Hz -> bin %d ; GC %.3f Hz -> bin %d\n", cron_hz, cb, gc_hz, gb);

    std::mt19937 rng(1234);
    std::normal_distribution<float> noise(0.0F, 0.02F);
    std::vector<float> win(sh.W * sh.F, 0.0F);
    const uint32_t feat = 0;
    for (uint32_t t = 0; t < sh.W; ++t) {
        const double tt = static_cast<double>(t) / SAMPLE_HZ;
        float v = 0.3F + 0.12F * static_cast<float>(std::sin(2 * M_PI * cron_hz * tt))
                  + 0.09F * static_cast<float>(std::sin(2 * M_PI * gc_hz * tt)) + noise(rng);
        win[t * sh.F + feat] = std::clamp(v, 0.0F, 1.0F);
    }
    std::vector<float> mag(sh.BINS * sh.F, 0.0F);
    if (!run_spectrum(s, sh, win.data(), mag.data())) {
        std::printf("   (fallo la inferencia)\n");
        return 1;
    }
    // Espectro de baja frecuencia (bins 1..12), con marcas en cron/GC.
    std::printf("\n   banda baja (feature %u):\n", feat);
    const uint32_t top = std::min<uint32_t>(13, sh.BINS);
    float mx = 1e-6F;
    for (uint32_t k = 1; k < top; ++k) {
        mx = std::max(mx, mag[k * sh.F + feat]);
    }
    for (uint32_t k = 1; k < top; ++k) {
        const float m = mag[k * sh.F + feat];
        const int len = static_cast<int>(m / mx * 34.0F + 0.5F);
        std::string b(static_cast<size_t>(std::max(0, len)), '#');
        const char *mk = (static_cast<int>(k) == cb) ? " <- cron"
                         : (static_cast<int>(k) == gb) ? " <- GC" : "";
        std::printf("   bin %2u  %.3f Hz  %-34s %6.2f%s\n", k, k * sh.binHz, b.c_str(), m, mk);
    }
    // Verdict: cron y GC entre los picos dominantes de la banda baja.
    std::vector<std::pair<float, int>> band;
    for (uint32_t k = 1; k < top; ++k) {
        band.emplace_back(mag[k * sh.F + feat], static_cast<int>(k));
    }
    std::sort(band.rbegin(), band.rend());
    const bool cron_top = band.size() >= 2 && (band[0].second == cb || band[1].second == cb);
    const bool gc_top = band.size() >= 3
                        && (band[0].second == gb || band[1].second == gb || band[2].second == gb);
    std::printf("\n   %s la NPU resolvio cron%s y GC%s desde el ruido.\n",
                (cron_top && gc_top) ? "OK:" : "X:", cron_top ? "" : " (no)", gc_top ? "" : " (no)");
    return (cron_top && gc_top) ? 0 : 1;
}

const char *bar(float frac)
{
    static const char *bars[] = {" ", "▁", "▂", "▃", "▄", "▅", "▆", "▇"};
    int i = static_cast<int>(std::clamp(frac, 0.0F, 1.0F) * 7.0F + 0.5F);
    return bars[i];
}

int do_live(HefSession &s, const Shape &sh, const std::string &feat_name)
{
    uint32_t feat = stream::kCpuBusyPct;
    if (!feat_name.empty()) {
        feat = static_cast<uint32_t>(std::atoi(feat_name.c_str())) % sh.F;
    }
    stream::TelemetryReader reader;
    stream::TelemetrySnapshot prev{}, curr{};
    reader.read(prev);
    prev.timestamp_ns = monotonic_ns();

    std::vector<float> hist(sh.W * sh.F, 0.0F);
    std::vector<float> mag(sh.BINS * sh.F, 0.0F);
    uint32_t filled = 0;
    std::printf("\033[2J");
    while (true) {
        timespec pause{0, 100000000}; // 100 ms -> 10 Hz
        nanosleep(&pause, nullptr);
        if (!reader.read(curr)) {
            continue;
        }
        curr.timestamp_ns = monotonic_ns();
        std::vector<float> feats(sh.F);
        stream::compute_features(prev, curr, feats.data());
        prev = curr;
        std::memmove(hist.data(), hist.data() + sh.F, (sh.W - 1) * sh.F * sizeof(float));
        for (uint32_t f = 0; f < sh.F; ++f) {
            hist[(sh.W - 1) * sh.F + f] = feats[f];
        }
        if (filled < sh.W) {
            ++filled;
            continue;
        }
        std::vector<float> win(sh.W * sh.F);
        for (uint32_t f = 0; f < sh.F; ++f) {
            float lo = 1e30F, hi = -1e30F;
            for (uint32_t t = 0; t < sh.W; ++t) {
                lo = std::min(lo, hist[t * sh.F + f]);
                hi = std::max(hi, hist[t * sh.F + f]);
            }
            const float span = hi - lo > 1e-6F ? hi - lo : 1.0F;
            for (uint32_t t = 0; t < sh.W; ++t) {
                win[t * sh.F + f] = (hist[t * sh.F + f] - lo) / span;
            }
        }
        if (!run_spectrum(s, sh, win.data(), mag.data())) {
            continue;
        }
        float mx = 1e-6F;
        for (uint32_t k = 1; k < sh.BINS; ++k) {
            mx = std::max(mx, mag[k * sh.F + feat]);
        }
        std::printf("\033[H fft-probe  espectro en vivo de la feature %u (NPU)   0-5 Hz\n\n", feat);
        std::string line = "  ";
        for (uint32_t k = 1; k < sh.BINS; ++k) {
            line += bar(mag[k * sh.F + feat] / mx);
        }
        std::printf("%s\033[K\n", line.c_str());
        std::printf("\n  (pico en %.3f Hz)\033[K\n",
                    static_cast<double>(peak_bin(mag.data(), feat, sh)) * sh.binHz);
        std::fflush(stdout);
    }
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    std::string hef = "models/telemetry/fft_conv.hef";
    enum { VERIFY, LIVE, CRON } mode = VERIFY;
    std::string feat;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--hef" && i + 1 < argc) {
            hef = argv[++i];
        } else if (a == "--live") {
            mode = LIVE;
        } else if (a == "--cron") {
            mode = CRON;
        } else if (a == "--feature" && i + 1 < argc) {
            feat = argv[++i];
        } else if (a == "-h" || a == "--help") {
            std::printf("fft-probe --hef RUTA [--verify | --cron | --live [--feature N]] [--solo]\n");
            return 0;
        }
    }

    SessionOptions opt;
    opt.hef_path = hef;
    opt.slots = 1;
    // Compartir la VDevice con el daemon en marcha (mismo group_id + scheduler):
    // el espectro corre en la MISMA NPU que HomePulse, aprovechando su ociosidad.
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

    // Forma leida del HEF: W = altura de la entrada, F = anchura, BINS = canales/2.
    Shape sh;
    sh.W = s->inputs()[0].height;
    sh.F = s->inputs()[0].width;
    sh.BINS = s->outputs()[0].features / 2;
    sh.binHz = SAMPLE_HZ / sh.W;
    if (sh.W == 0 || sh.F == 0 || sh.BINS == 0) {
        std::fprintf(stderr, "fft-probe: forma invalida del HEF (W=%u F=%u BINS=%u)\n",
                     sh.W, sh.F, sh.BINS);
        return 1;
    }

    if (mode == LIVE) {
        return do_live(*s, sh, feat);
    }
    if (mode == CRON) {
        return do_cron(*s, sh);
    }
    return do_verify(*s, sh);
}
