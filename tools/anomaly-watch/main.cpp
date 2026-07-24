// anomaly-watch: detecta estados NOVEL/desconocidos de la telemetria con un
// autoencoder en el NPU ocioso, VIA EL DAEMON (cliente, prioridad de fondo: no
// toca el path latency-critico del clasificador, protegido por el sprint 1).
//
// El clasificador asigna un estado conocido; el autoencoder hace algo distinto:
// reconstruye la ventana y el ERROR de reconstruccion mide cuanto se parece la
// telemetria a lo aprendido como normal. Error alto = anomalia. El score (MSE en
// espacio cuantizado, sin depender del qp de salida) se AUTOBASELINA en un warmup
// -media/desv de lo normal- y se marca anomalia lo que se desvia K sigmas de forma
// sostenida. Publica /var/lib/p5hrt/anomaly.txt (score, z, estado, features que
// peor reconstruyen).

#include "p5hrt/client.hpp"
#include "p5hrt/clock.hpp"
#include "p5hrt/stream/telemetry.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
const char *FEAT[F] = {"cpu_busy",  "cpu_user",   "cpu_system", "cpu_iowait",
                       "load1",     "mem_used",   "disk_read",  "disk_write",
                       "net_rx",    "net_tx",     "proc_count", "fork_rate",
                       "ctxt_rate", "procs_running", "tcp_conn", "thermal"};

uint8_t quantize(float v, float scale, float zp)
{
    const float s = scale != 0.0F ? scale : 1.0F;
    return static_cast<uint8_t>(std::clamp(v / s + zp + 0.5F, 0.0F, 255.0F));
}

} // namespace

int main(int argc, char **argv)
{
    std::string socket = "/run/p5hrt/p5hrtd.sock";
    std::string status = "/var/lib/p5hrt/anomaly.txt";
    std::string model = "telemetry-ae";
    uint32_t warmup = 300; // ventanas para aprender el baseline normal (~30s)
    double kz = 6.0;       // sigmas sobre el baseline para marcar anomalia
    uint32_t hold = 5;     // ventanas consecutivas sobre umbral -> anomalia
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        auto next = [&]() { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--socket") {
            socket = next();
        } else if (a == "--status") {
            status = next();
        } else if (a == "--model") {
            model = next();
        } else if (a == "--warmup") {
            warmup = static_cast<uint32_t>(std::atoi(next()));
        } else if (a == "--k") {
            kz = std::atof(next());
        } else if (a == "-h" || a == "--help") {
            std::printf("anomaly-watch [--socket S] [--status F] [--model M] [--warmup N] [--k SIGMAS]\n");
            return 0;
        }
    }

    Client client;
    std::string err;
    if (!client.connect(socket, err) || !client.open_session(1, 1, err, model, 0)) {
        std::fprintf(stderr, "anomaly-watch: no abre sesion %s: %s\n", model.c_str(), err.c_str());
        return 1;
    }
    const uint64_t in_bytes = client.input_size();
    const uint64_t out_bytes = client.output_size();
    const uint32_t W = static_cast<uint32_t>(in_bytes / F);
    if (in_bytes != static_cast<uint64_t>(W) * F || out_bytes != in_bytes || W == 0) {
        std::fprintf(stderr, "anomaly-watch: forma inesperada in=%llu out=%llu (autoencoder %ux%u?)\n",
                     static_cast<unsigned long long>(in_bytes),
                     static_cast<unsigned long long>(out_bytes), W, F);
        return 1;
    }
    const float qs = client.model().input_qp_scale;
    const float qz = client.model().input_qp_zp;
    std::printf("anomaly-watch: autoencoder %s %ux%u, warmup %u ventanas, k=%.1f sigma\n",
                model.c_str(), W, F, warmup, kz);
    std::fflush(stdout);

    stream::TelemetryReader reader;
    stream::TelemetrySnapshot prev{}, curr{};
    reader.read(prev);
    prev.timestamp_ns = monotonic_ns();

    std::vector<float> hist(static_cast<size_t>(W) * F, 0.0F);
    std::vector<uint8_t> in_q(static_cast<size_t>(W) * F, 0);
    uint32_t filled = 0, seq = 1;
    // Baseline en linea (Welford) del MSE normal; se congela mientras hay anomalia.
    double count = 0, mean = 0, m2 = 0;
    uint32_t over = 0;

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

        // Normalizar (raw*scale, clip [0,1]) y cuantizar a la entrada del modelo.
        uint8_t *ibuf = client.input_buffer(0);
        for (uint32_t t = 0; t < W; ++t) {
            for (uint32_t f = 0; f < F; ++f) {
                const float norm = std::clamp(hist[t * F + f] * SCALE[f], 0.0F, 1.0F);
                const uint8_t q = quantize(norm, qs, qz);
                ibuf[t * F + f] = q;
                in_q[t * F + f] = q; // copia para el MSE (submit puede reusar el buffer)
            }
        }
        if (!client.submit(0, seq++, monotonic_ns())) {
            continue;
        }
        client.notify_daemon();
        Client::Completion comp;
        if (!client.wait_completion(comp, 2000, 600) || !comp.ok()) {
            continue;
        }
        const uint8_t *obuf = client.output_buffer(0);

        // MSE en espacio cuantizado + error por feature (que reconstruye peor).
        double sse = 0.0;
        double feat_err[F] = {0};
        for (uint32_t t = 0; t < W; ++t) {
            for (uint32_t f = 0; f < F; ++f) {
                const double d = static_cast<double>(in_q[t * F + f]) - obuf[t * F + f];
                sse += d * d;
                feat_err[f] += d * d;
            }
        }
        const double mse = sse / (static_cast<double>(W) * F);

        // z-score contra el baseline; marcar anomalia si se sostiene K sigmas.
        const double sd = count > 1 ? std::sqrt(m2 / (count - 1)) : 0.0;
        const double z = sd > 1e-9 ? (mse - mean) / sd : 0.0;
        const bool warm = count < warmup;
        const bool anomalous = !warm && z >= kz;
        if (anomalous) {
            ++over;
        } else {
            over = 0;
        }
        const bool alert = over >= hold;

        // Actualizar el baseline salvo durante una alerta (no contaminar lo normal).
        if (warm || !alert) {
            count += 1;
            const double delta = mse - mean;
            mean += delta / count;
            m2 += delta * (mse - mean);
        }

        // feature que peor reconstruye (candidato de "que" es anomalo)
        uint32_t worst = 0;
        for (uint32_t f = 1; f < F; ++f) {
            if (feat_err[f] > feat_err[worst]) {
                worst = f;
            }
        }

        const double up = static_cast<double>(monotonic_ns()) / 1e9;
        if (alert) {
            std::printf("[%.0fs] ANOMALIA  mse=%.1f  z=%.1f sigma  (baseline %.1f+-%.1f)  peor=%s\n",
                        up, mse, z, mean, sd, FEAT[worst]);
            std::fflush(stdout);
        }
        if (FILE *sf = std::fopen(status.c_str(), "w")) {
            std::fprintf(sf, "# anomaly-watch: autoencoder de novedad en la NPU\n");
            std::fprintf(sf, "state=%s mse=%.2f z=%.2f baseline=%.2f sd=%.2f warm=%d worst=%s uptime_s=%.0f\n",
                         alert ? "anomalo" : (warm ? "warmup" : "normal"), mse, z, mean, sd,
                         warm ? 1 : 0, FEAT[worst], up);
            std::fclose(sf);
        }
    }
    return 0;
}
