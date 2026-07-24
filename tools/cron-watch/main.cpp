// cron-watch: detecta periodicidades de fondo -cron, GC, flushes periodicos-
// escuchando la telemetria y corriendo la FFT de ventana larga (modelo fft-long)
// en la NPU ociosa VIA EL DAEMON. Es un cliente: comparte el Hailo con homepulse
// por el scheduler, sin tomar el dispositivo de otro proceso (la VDevice no se
// comparte entre procesos). Cada pocos segundos proyecta la ventana de 51.2 s al
// espectro de baja frecuencia y publica las lineas espectrales -las tareas de
// fondo que laten- en el log y en un fichero de estado.
//
// El zp de la salida no viaja en el handshake; se autocalibra: una ventana plana
// da re=im=0 en los bins AC, asi que su valor cuantizado ES el zp.

#include "p5hrt/client.hpp"
#include "p5hrt/clock.hpp"
#include "p5hrt/stream/telemetry.hpp"

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

using namespace p5hrt;

namespace {

constexpr double SAMPLE_HZ = 10.0;
constexpr uint32_t F = 16;

const char *FEAT[F] = {"cpu_busy",  "cpu_user",   "cpu_system", "cpu_iowait",
                       "load1",     "mem_used",   "disk_read",  "disk_write",
                       "net_rx",    "net_tx",     "proc_count", "fork_rate",
                       "ctxt_rate", "procs_running", "tcp_conn", "thermal"};

uint8_t quantize(float v, float scale, float zp)
{
    const float s = scale != 0.0F ? scale : 1.0F;
    return static_cast<uint8_t>(std::clamp(v / s + zp + 0.5F, 0.0F, 255.0F));
}

struct Hit {
    uint32_t feat;
    int bin;
    double period_s;
    double hz;
    double ratio;
};

} // namespace

int main(int argc, char **argv)
{
    std::string socket = "/run/p5hrt/p5hrtd.sock";
    std::string status = "/var/lib/p5hrt/cron-detect.txt";
    int update_s = 5;
    double thresh = 6.0; // ratio pico/mediana para considerar una linea "real"
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--socket" && i + 1 < argc) {
            socket = argv[++i];
        } else if (a == "--status" && i + 1 < argc) {
            status = argv[++i];
        } else if (a == "--update" && i + 1 < argc) {
            update_s = std::atoi(argv[++i]);
        } else if (a == "--threshold" && i + 1 < argc) {
            thresh = std::atof(argv[++i]);
        } else if (a == "-h" || a == "--help") {
            std::printf("cron-watch [--socket S] [--status F] [--update SEG] [--threshold R]\n");
            return 0;
        }
    }

    Client client;
    std::string err;
    if (!client.connect(socket, err)) {
        std::fprintf(stderr, "cron-watch: no conecta a %s: %s\n", socket.c_str(), err.c_str());
        return 1;
    }
    if (!client.open_session(1, 1, err, "fft-long", 0)) {
        std::fprintf(stderr, "cron-watch: no abre sesion fft-long: %s\n", err.c_str());
        return 1;
    }
    const uint64_t in_bytes = client.input_size();
    const uint64_t out_bytes = client.output_size();
    const uint32_t W = static_cast<uint32_t>(in_bytes / F);
    const uint32_t BINS = static_cast<uint32_t>(out_bytes / (2 * F));
    const double binHz = SAMPLE_HZ / W;
    const uint32_t chan = 2 * BINS;
    const float qs = client.model().input_qp_scale;
    const float qz = client.model().input_qp_zp;
    if (in_bytes != static_cast<uint64_t>(W) * F || W == 0 || BINS == 0) {
        std::fprintf(stderr, "cron-watch: forma inesperada in=%llu out=%llu\n",
                     static_cast<unsigned long long>(in_bytes),
                     static_cast<unsigned long long>(out_bytes));
        return 1;
    }
    std::printf("cron-watch: fft-long %ux%u, %u bins, %.4f Hz/bin, ventana %.1f s\n", W, F, BINS,
                binHz, W / SAMPLE_HZ);

    // Autocalibrar zp de la salida con una ventana plana (AC = 0 -> valor = zp).
    uint8_t *ibuf = client.input_buffer(0);
    std::memset(ibuf, quantize(0.5F, qs, qz), in_bytes);
    client.submit(0, 0, monotonic_ns());
    client.notify_daemon();
    Client::Completion comp;
    if (!client.wait_completion(comp, 3000, 0) || !comp.ok()) {
        std::fprintf(stderr, "cron-watch: fallo la calibracion de zp\n");
        return 1;
    }
    const uint8_t *obuf = client.output_buffer(0);
    double zsum = 0.0;
    int zn = 0;
    for (uint32_t f = 0; f < F; ++f) {
        for (uint32_t k = 1; k < BINS; ++k) {
            zsum += obuf[f * chan + k];
            zsum += obuf[f * chan + BINS + k];
            zn += 2;
        }
    }
    const double zp = zn ? zsum / zn : 0.0;
    std::printf("cron-watch: zp de salida autocalibrado = %.1f\n", zp);
    std::fflush(stdout);

    stream::TelemetryReader reader;
    stream::TelemetrySnapshot prev{}, curr{};
    reader.read(prev);
    prev.timestamp_ns = monotonic_ns();

    std::vector<float> hist(static_cast<size_t>(W) * F, 0.0F);
    std::vector<float> win(static_cast<size_t>(W) * F, 0.0F);
    std::vector<double> band(BINS, 0.0);
    uint32_t filled = 0, seq = 1, since_update = 0;
    const uint32_t update_samples = static_cast<uint32_t>(std::max(1, update_s) * 10);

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
        std::memmove(hist.data(), hist.data() + F, (static_cast<size_t>(W) - 1) * F * sizeof(float));
        for (uint32_t f = 0; f < F; ++f) {
            hist[(static_cast<size_t>(W) - 1) * F + f] = feats[f];
        }
        if (filled < W) {
            ++filled;
            continue;
        }
        if (++since_update < update_samples) {
            continue;
        }
        since_update = 0;

        // Normalizar cada feature por min-max de la ventana (espectro sin unidad).
        for (uint32_t f = 0; f < F; ++f) {
            float lo = 1e30F, hi = -1e30F;
            for (uint32_t t = 0; t < W; ++t) {
                const float v = hist[static_cast<size_t>(t) * F + f];
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
            const float span = hi - lo;
            for (uint32_t t = 0; t < W; ++t) {
                win[static_cast<size_t>(t) * F + f] =
                    span > 1e-6F ? (hist[static_cast<size_t>(t) * F + f] - lo) / span : 0.0F;
            }
        }
        ibuf = client.input_buffer(0);
        for (uint32_t t = 0; t < W; ++t) {
            for (uint32_t f = 0; f < F; ++f) {
                ibuf[t * F + f] = quantize(win[static_cast<size_t>(t) * F + f], qs, qz);
            }
        }
        if (!client.submit(0, seq++, monotonic_ns())) {
            continue;
        }
        client.notify_daemon();
        if (!client.wait_completion(comp, 3000, 0) || !comp.ok()) {
            std::fprintf(stderr, "cron-watch: inferencia fallida\n");
            continue;
        }
        obuf = client.output_buffer(0);

        // Detectar lineas espectrales por feature. Se ignora DC (k=0) y el bin 1
        // (periodos > ~34 s: deriva/tendencia, no periodicidad). Un pico es "real"
        // si supera thresh veces la mediana de la banda.
        std::vector<Hit> hits;
        for (uint32_t f = 0; f < F; ++f) {
            int peak = 2;
            double peakv = -1.0;
            for (uint32_t k = 2; k < BINS; ++k) {
                const double re = static_cast<double>(obuf[f * chan + k]) - zp;
                const double im = static_cast<double>(obuf[f * chan + BINS + k]) - zp;
                const double p = re * re + im * im;
                band[k] = p;
                if (p > peakv) {
                    peakv = p;
                    peak = static_cast<int>(k);
                }
            }
            std::vector<double> sorted(band.begin() + 2, band.begin() + BINS);
            std::sort(sorted.begin(), sorted.end());
            const double median = sorted.empty() ? 0.0 : sorted[sorted.size() / 2];
            const double ratio = peakv / std::max(median, 1.0);
            if (ratio >= thresh && peakv > 4.0) {
                hits.push_back({f, peak, 1.0 / (peak * binHz), peak * binHz, ratio});
            }
        }
        std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.ratio > b.ratio; });

        // Log + fichero de estado.
        char ts[32];
        const double up = static_cast<double>(monotonic_ns()) / 1e9;
        std::snprintf(ts, sizeof(ts), "%.0fs", up);
        if (hits.empty()) {
            std::printf("[%s] sin periodicidades significativas (banda 0.04-%.2f Hz)\n", ts,
                        (BINS - 1) * binHz);
        } else {
            std::printf("[%s] %zu periodicidad(es) detectada(s) en la NPU:\n", ts, hits.size());
            for (const Hit &h : hits) {
                std::printf("   %-13s cada ~%5.1f s  (%.4f Hz, bin %d)  fuerza x%.0f\n", FEAT[h.feat],
                            h.period_s, h.hz, h.bin, h.ratio);
            }
        }
        std::fflush(stdout);

        FILE *sf = std::fopen(status.c_str(), "w");
        if (sf) {
            std::fprintf(sf, "# cron-watch: periodicidades de fondo (FFT larga en la NPU)\n");
            std::fprintf(sf, "uptime_s=%.0f window_s=%.1f bins=%u res_hz=%.4f hits=%zu\n", up,
                         W / SAMPLE_HZ, BINS, binHz, hits.size());
            for (const Hit &h : hits) {
                std::fprintf(sf, "feature=%s period_s=%.1f hz=%.4f bin=%d strength=%.1f\n",
                             FEAT[h.feat], h.period_s, h.hz, h.bin, h.ratio);
            }
            std::fclose(sf);
        }
    }
    return 0;
}
