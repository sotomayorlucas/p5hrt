// HomePulse (precursor de MVP 2): flujo completo de telemetría no visual.
//
// Ata las cuatro piezas de MVP 2: la fuente de telemetría de la Pi captura en
// un hilo, el motor de ventanas construye tensores de tamaño fijo, el
// cuantizador los convierte a la entrada del modelo, y el daemon los clasifica
// en el Hailo. La interfaz aquí es una línea de estado por consola; la interfaz
// gráfica es Beta 1.
//
// El desglose de latencia por etapa -captura, ventana, cola, inferencia,
// respuesta- es un criterio de salida de MVP 2, así que es lo que más se mide.

#include "p5hrt/client.hpp"
#include "p5hrt/clock.hpp"
#include "p5hrt/preprocess/window_quantizer.hpp"
#include "p5hrt/stats.hpp"
#include "p5hrt/stream/sample_history.hpp"
#include "p5hrt/stream/telemetry.hpp"
#include "p5hrt/stream/window.hpp"

#include "telemetry_model.hpp"

#include <atomic>
#include <cinttypes>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace {

using namespace p5hrt;
using namespace p5hrt::homepulse;

std::atomic<bool> g_stop{false};
void handle_signal(int) { g_stop.store(true, std::memory_order_release); }

enum class Profile { Latency, Balanced, Throughput };

struct Options {
    std::string socket_path = "/run/p5hrt/p5hrtd.sock";
    std::string model;          // vacio: el unico modelo cargado en el daemon
    stream::SourceSet sources = stream::SourceSet::all(); // fuentes de telemetria activas
    double interval_ms = 100.0; // cadencia de captura (10 Hz por defecto)
    bool stress = false;        // captura tan rápido como se pueda
    Profile profile = Profile::Latency;
    double duration_s = 0.0; // 0 = hasta SIGINT
    int capture_cpu = -1;
    int process_cpu = -1;
};

const char *profile_name(Profile p)
{
    switch (p) {
    case Profile::Latency:
        return "latency";
    case Profile::Balanced:
        return "balanced";
    case Profile::Throughput:
        return "throughput";
    }
    return "?";
}

// El perfil fija el stride de ventana y los trabajos en vuelo. En telemetría
// real (lento) latency es lo natural: una ventana por muestra nueva, enviada de
// inmediato. throughput acumula y llena el pipeline, útil para estresar.
void profile_params(Profile p, uint32_t &stride, uint32_t &in_flight)
{
    switch (p) {
    case Profile::Latency:
        stride = 1;
        in_flight = 1;
        break;
    case Profile::Balanced:
        stride = kWindowSamples / 2;
        in_flight = 2;
        break;
    case Profile::Throughput:
        stride = kWindowSamples;
        in_flight = 4;
        break;
    }
}

void pin(int cpu)
{
    if (cpu < 0) {
        return;
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(static_cast<size_t>(cpu), &set);
    ::sched_setaffinity(0, sizeof(set), &set);
}

// Estado compartido entre el hilo de captura y el de proceso. La historia es
// SPSC sin cerrojo; el cv solo evita que el proceso gire en vacío esperando
// muestras nuevas.
struct Shared {
    stream::SampleHistory *history = nullptr;
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic<uint64_t> appended{0};
    std::atomic<uint64_t> capture_drops{0};
};

void capture_loop(const Options &options, Shared &shared)
{
    pin(options.capture_cpu);
    stream::TelemetryReader reader(stream::detect_default_disk(),
                                   stream::detect_default_interface(), options.sources);
    stream::TelemetrySnapshot prev{};
    stream::TelemetrySnapshot curr{};

    bool have_prev = false;
    reader.read(prev);
    prev.timestamp_ns = monotonic_ns();
    have_prev = true;

    const auto interval = std::chrono::duration<double, std::milli>(options.interval_ms);

    while (!g_stop.load(std::memory_order_acquire)) {
        if (!options.stress) {
            std::this_thread::sleep_for(interval);
        }
        if (!reader.read(curr)) {
            continue;
        }
        curr.timestamp_ns = monotonic_ns();
        if (have_prev) {
            float features[kFeatures];
            stream::compute_features(prev, curr, features);
            shared.history->append(curr.timestamp_ns, features);
            shared.appended.fetch_add(1, std::memory_order_relaxed);
            shared.cv.notify_one();
        }
        prev = curr;
        have_prev = true;

        // En modo estrés, en lugar de re-leer /proc a máxima velocidad (que
        // saturaría la E/S de /proc y no el pipeline), se reusa la última
        // lectura con un timestamp nuevo: alimenta ventanas tan rápido como el
        // consumidor las pida.
        if (options.stress) {
            for (int i = 0; i < 63 && !g_stop.load(std::memory_order_acquire); ++i) {
                float features[kFeatures];
                stream::compute_features(prev, curr, features);
                curr.timestamp_ns = monotonic_ns();
                shared.history->append(curr.timestamp_ns, features);
                shared.appended.fetch_add(1, std::memory_order_relaxed);
            }
            shared.cv.notify_one();
        }
    }
    shared.cv.notify_all();
}

struct StageStats {
    LatencyRecorder sample_age; // captura -> ventana (edad de la muestra fresca)
    LatencyRecorder build;      // construcción de la ventana
    LatencyRecorder prep;       // cuantización + escritura en la arena
    LatencyRecorder queue;      // encolado -> run_async en el daemon
    LatencyRecorder inference;  // run_async -> fin en HailoRT
    LatencyRecorder response;   // fin -> recepción en el cliente
    LatencyRecorder total;      // muestra fresca -> resultado

    explicit StageStats(size_t cap)
        : sample_age(cap), build(cap), prep(cap), queue(cap), inference(cap), response(cap),
          total(cap)
    {
    }
};

void print_status(uint64_t now_ns, uint64_t start_ns, const std::atomic<uint32_t> &current_class,
                  uint64_t inferences, uint64_t windows_skipped, uint64_t capture_count,
                  StageStats &stats, uint64_t busy_ns)
{
    const double elapsed = static_cast<double>(now_ns - start_ns) / 1e9;
    const LatencySummary total = stats.total.summarize();
    const LatencySummary inf = stats.inference.summarize();
    const LatencySummary age = stats.sample_age.summarize();
    const LatencySummary queue = stats.queue.summarize();
    const LatencySummary resp = stats.response.summarize();

    const uint32_t cls = current_class.load(std::memory_order_relaxed);
    const std::string_view label = cls < kClasses ? kStateNames[cls] : "?";

    std::printf("\n[%6.1fs] estado=%-15.*s  inferencias=%" PRIu64 " (%.1f/s)  ventanas_descartadas=%"
                PRIu64 "  muestras=%" PRIu64 "\n",
                elapsed, static_cast<int>(label.size()), label.data(), inferences,
                elapsed > 0 ? static_cast<double>(inferences) / elapsed : 0.0, windows_skipped,
                capture_count);
    std::printf("  latencia (us)  captura->ventana p50=%.0f  cola p50=%.0f  inferencia p50=%.0f  "
                "respuesta p50=%.0f\n",
                age.p50_us, queue.p50_us, inf.p50_us, resp.p50_us);
    std::printf("  extremo a extremo (muestra->resultado)  p50=%.0f us  p99=%.0f us  max=%.0f us\n",
                total.p50_us, total.p99_us, total.max_us);
    const double busy_pct =
        elapsed > 0 ? 100.0 * (static_cast<double>(busy_ns) / 1e9) / elapsed : 0.0;
    std::printf("  ocupacion NPU %.2f%%  (telemetria lenta deja el Hailo casi libre; esperado)\n",
                busy_pct);
}

int argmax_u8(const uint8_t *data, size_t n)
{
    int best = 0;
    uint8_t best_value = data[0];
    for (size_t i = 1; i < n; ++i) {
        if (data[i] > best_value) {
            best_value = data[i];
            best = static_cast<int>(i);
        }
    }
    return best;
}

void print_usage(std::FILE *out)
{
    std::fprintf(out,
                 "HomePulse - clasificador de telemetria por p5hrtd\n\n"
                 "Uso: homepulse [opciones]\n\n"
                 "  --socket RUTA     Socket del daemon (/run/p5hrt/p5hrtd.sock).\n"
                 "  --model NOMBRE    Modelo a usar (vacio: el unico cargado).\n"
                 "  --disable-source F  Apaga una fuente de telemetria (repetible):\n"
                 "                      cpu memory disk network process connections thermal.\n"
                 "  --interval-ms N   Cadencia de captura en ms (100 = 10 Hz).\n"
                 "  --stress          Alimenta ventanas a maxima velocidad (estres del motor).\n"
                 "  --profile P       latency | balanced | throughput.\n"
                 "  --duration S      Segundos a ejecutar (0 = hasta Ctrl-C).\n"
                 "  --capture-cpu N   Fija el hilo de captura a un nucleo.\n"
                 "  --process-cpu N   Fija el hilo de proceso a un nucleo.\n"
                 "  -h, --help        Esta ayuda.\n");
}

} // namespace

int main(int argc, char **argv)
{
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto next = [&](const char *what) -> std::string_view {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "homepulse: %s necesita un valor\n", what);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "-h" || arg == "--help") {
            print_usage(stdout);
            return 0;
        } else if (arg == "--stress") {
            options.stress = true;
        } else if (arg == "--socket") {
            options.socket_path = next("--socket");
        } else if (arg == "--model") {
            options.model = next("--model");
        } else if (arg == "--disable-source") {
            const std::string_view name = next("--disable-source");
            if (!options.sources.disable_by_name(name)) {
                std::fprintf(stderr, "homepulse: fuente desconocida '%.*s'\n",
                             static_cast<int>(name.size()), name.data());
                return 2;
            }
        } else if (arg == "--interval-ms") {
            options.interval_ms = std::stod(std::string(next("--interval-ms")));
        } else if (arg == "--duration") {
            options.duration_s = std::stod(std::string(next("--duration")));
        } else if (arg == "--capture-cpu") {
            options.capture_cpu = std::atoi(std::string(next("--capture-cpu")).c_str());
        } else if (arg == "--process-cpu") {
            options.process_cpu = std::atoi(std::string(next("--process-cpu")).c_str());
        } else if (arg == "--profile") {
            const std::string_view p = next("--profile");
            if (p == "latency") {
                options.profile = Profile::Latency;
            } else if (p == "balanced") {
                options.profile = Profile::Balanced;
            } else if (p == "throughput") {
                options.profile = Profile::Throughput;
            } else {
                std::fprintf(stderr, "homepulse: perfil desconocido '%.*s'\n",
                             static_cast<int>(p.size()), p.data());
                return 2;
            }
        } else {
            std::fprintf(stderr, "homepulse: argumento desconocido '%.*s'\n",
                         static_cast<int>(arg.size()), arg.data());
            return 2;
        }
    }

    uint32_t stride = 1;
    uint32_t in_flight = 1;
    profile_params(options.profile, stride, in_flight);

    Client client;
    std::string error;
    if (!client.connect(options.socket_path, error)) {
        std::fprintf(stderr, "homepulse: no se pudo conectar: %s\n", error.c_str());
        return 1;
    }
    if (!client.open_session(in_flight + 1, in_flight, error, options.model)) {
        std::fprintf(stderr, "homepulse: no se pudo abrir la sesion: %s\n", error.c_str());
        return 1;
    }

    // El modelo cargado en el daemon tiene que ser el de telemetría: entrada de
    // kWindowSamples*kFeatures bytes, salida de kClasses. Si no, se aborta con
    // un mensaje claro en vez de producir basura silenciosa.
    const uint64_t expect_in = static_cast<uint64_t>(kWindowSamples) * kFeatures;
    if (client.input_size() != expect_in || client.output_size() != kClasses) {
        std::fprintf(stderr,
                     "homepulse: el daemon tiene cargado un modelo incompatible.\n"
                     "  esperado: entrada %" PRIu64 " bytes, salida %u bytes\n"
                     "  daemon:   entrada %" PRIu64 " bytes, salida %" PRIu64 " bytes\n"
                     "  Arranca p5hrtd con --models models/telemetry\n",
                     expect_in, kClasses, client.input_size(), client.output_size());
        return 1;
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    // Historia con holgura amplia sobre la ventana, para que el productor no
    // lape al consumidor: 8x el tamaño de ventana.
    stream::SampleHistory history(kFeatures, kWindowSamples * 8);
    stream::WindowSpec spec;
    spec.count = kWindowSamples;
    spec.stride = stride;
    stream::Windower windower(history, spec);

    preprocess::QuantizeParams quant;
    quant.qp_scale = client.model().input_qp_scale;
    quant.qp_zp = client.model().input_qp_zp;
    quant.limvals_min = client.model().input_limvals_min;
    quant.limvals_max = client.model().input_limvals_max;
    preprocess::WindowQuantizer quantizer(kFeatures, quant);
    quantizer.set_normalization(std::array<float, kFeatures>{}.data(), kFeatureScale.data());

    Shared shared;
    shared.history = &history;

    std::printf("HomePulse: perfil=%s  captura=%s  modelo=%s  qp_scale=%.5f qp_zp=%.1f\n",
                profile_name(options.profile), options.stress ? "estres" : "tiempo real",
                client.model().name.c_str(), quant.qp_scale, quant.qp_zp);
    std::printf("estados: ");
    for (uint32_t c = 0; c < kClasses; ++c) {
        std::printf("%.*s ", static_cast<int>(kStateNames[c].size()), kStateNames[c].data());
    }
    std::printf("\n(modelo sin entrenar: la clasificacion aun no es significativa; se valida el "
                "flujo y las latencias)\n");
    std::printf("fuentes: ");
    for (uint32_t s = 0; s < stream::kTelemetrySourceCount; ++s) {
        const auto source = static_cast<stream::TelemetrySource>(s);
        const std::string_view name = stream::source_name(source);
        std::printf("%.*s=%s ", static_cast<int>(name.size()), name.data(),
                    options.sources.is_on(source) ? "on" : "OFF");
    }
    std::printf("\n");

    std::thread capture(capture_loop, std::cref(options), std::ref(shared));
    pin(options.process_cpu);

    StageStats stats(2000000);
    std::atomic<uint32_t> current_class{kClasses};
    uint64_t inferences = 0;
    uint64_t busy_ns = 0;
    const uint64_t start_ns = monotonic_ns();
    uint64_t last_status_ns = start_ns;
    const uint64_t duration_ns = static_cast<uint64_t>(options.duration_s * 1e9);

    while (!g_stop.load(std::memory_order_acquire)) {
        if (duration_ns > 0 && monotonic_ns() - start_ns >= duration_ns) {
            break;
        }

        stream::WindowResult window;
        if (!windower.try_build(window)) {
            // Sin ventana nueva: esperar a que la captura avise, sin girar.
            std::unique_lock<std::mutex> lock(shared.mutex);
            shared.cv.wait_for(lock, std::chrono::milliseconds(200));
            continue;
        }

        // Cuantizar la ventana directamente en la arena de entrada del cliente.
        const uint64_t prep_start = monotonic_ns();
        quantizer.quantize(windower.tensor(), client.input_buffer(0), kWindowSamples);
        const uint64_t enqueue_ns = monotonic_ns();

        stats.sample_age.add(window.built_at_ns - window.newest_sample_ns);
        stats.build.add(window.built_at_ns >= window.newest_sample_ns
                            ? prep_start - window.built_at_ns
                            : 0);
        stats.prep.add(enqueue_ns - prep_start);

        if (!client.submit(0, static_cast<uint32_t>(inferences), enqueue_ns)) {
            continue; // anillo lleno; en latency con in-flight 1 no deberia pasar
        }
        client.notify_daemon();

        Client::Completion completion;
        if (!client.wait_completion(completion, 5000)) {
            std::fprintf(stderr, "homepulse: el daemon no respondio a tiempo\n");
            break;
        }
        const uint64_t received_ns = monotonic_ns();

        if (completion.ok()) {
            const int cls = argmax_u8(client.output_buffer(0), kClasses);
            current_class.store(static_cast<uint32_t>(cls), std::memory_order_relaxed);
            stats.queue.add(completion.submit_ns - completion.enqueue_ns);
            stats.inference.add(completion.complete_ns - completion.submit_ns);
            stats.response.add(received_ns - completion.complete_ns);
            stats.total.add(received_ns - window.newest_sample_ns);
            busy_ns += completion.complete_ns - completion.submit_ns;
            ++inferences;
        }

        const uint64_t now = monotonic_ns();
        if (now - last_status_ns >= 1000000000ULL) {
            print_status(now, start_ns, current_class, inferences, windower.windows_skipped(),
                         shared.appended.load(std::memory_order_relaxed), stats, busy_ns);
            last_status_ns = now;
        }
    }

    g_stop.store(true, std::memory_order_release);
    shared.cv.notify_all();
    capture.join();

    std::printf("\n=== resumen ===\n");
    print_status(monotonic_ns(), start_ns, current_class, inferences, windower.windows_skipped(),
                 shared.appended.load(std::memory_order_relaxed), stats, busy_ns);
    std::printf("lecturas rotas de ventana: %" PRIu64 "\n", windower.torn_reads());
    return 0;
}
