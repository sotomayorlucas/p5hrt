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
#include "p5hrt/persist/dataset.hpp"
#include "p5hrt/persist/event_log.hpp"
#include "p5hrt/preprocess/window_quantizer.hpp"
#include "p5hrt/stats.hpp"
#include "p5hrt/stream/sample_history.hpp"
#include "p5hrt/stream/telemetry.hpp"
#include "p5hrt/stream/window.hpp"

#include "telemetry_model.hpp"
#include "model_guard.hpp"

#include <atomic>
#include <cinttypes>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace p5hrt;
using namespace p5hrt::homepulse;

std::atomic<bool> g_stop{false};
void handle_signal(int) { g_stop.store(true, std::memory_order_release); }
// Rollback forzado por el operador (SIGUSR1): dispara el fallback a telemetry-v1
// en caliente sin esperar a un fallo. Tambien es como se valida el hot-swap.
std::atomic<bool> g_force_fallback{false};
void handle_sigusr1(int) { g_force_fallback.store(true, std::memory_order_release); }

enum class Profile { Latency, Balanced, Throughput };

struct Options {
    std::string socket_path = "/run/p5hrt/p5hrtd.sock";
    std::string model;          // vacio: el unico modelo cargado en el daemon
    stream::SourceSet sources = stream::SourceSet::all(); // fuentes de telemetria activas
    std::string log_path;                 // vacio: no se registran eventos
    uint64_t log_capacity = 131072;       // ~1.5 dias a 1 evento/s; potencia de dos
    std::string dump_log;                 // si se da, vuelca ese registro y sale
    std::string mark_log;                 // si se da, marca un falso positivo y sale
    uint64_t mark_event = 0;              // seq del evento a corregir
    std::string mark_correct;             // nombre del estado correcto
    std::string view_log;                 // si se da, muestra la vista viva y sale
    double refresh_ms = 1000.0;           // refresco de la vista viva
    std::string record_path;              // si se da, captura datos etiquetados y sale
    std::string record_label;             // etiqueta (estado) de la captura
    std::string dataset_info;             // si se da, describe un dataset y sale
    double interval_ms = 100.0; // cadencia de captura (10 Hz por defecto)
    bool stress = false;        // captura tan rápido como se pueda
    Profile profile = Profile::Latency;
    double duration_s = 0.0; // 0 = hasta SIGINT
    int capture_cpu = -1;
    int process_cpu = -1;
    // Auto-rollback en caliente (Feature B).
    bool health = true;                            // vigilancia + rollback activados
    std::string fallback_model = "telemetry-v1";   // modelo de refugio
    uint32_t fail_burst = 5;                        // fallos/stalls consecutivos -> fallback
    double drift_factor = 0.0;                      // 0 = drift-latencia off (default seguro)
    uint32_t drift_window = 30;                     // frames consecutivos para el drift
    uint32_t max_switches = 2;                      // flap-guard: luego latch en v1
    std::string switch_log = "/var/lib/p5hrt/model-switch.txt";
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

// Separación entre el top-1 y el top-2 de los logits uint8, en [0,1]: una
// confianza barata sin softmax. 0 = empate (el modelo no separó).
float top1_margin(const uint8_t *data, size_t n)
{
    uint8_t top1 = 0, top2 = 0;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t v = data[i];
        if (v >= top1) {
            top2 = top1;
            top1 = v;
        } else if (v > top2) {
            top2 = v;
        }
    }
    return static_cast<float>(top1 - top2) / 255.0F;
}

const char *state_label(uint32_t state)
{
    return state < kClasses ? kStateNames[state].data() : "-";
}

int state_index(const std::string &name)
{
    for (uint32_t c = 0; c < kClasses; ++c) {
        if (name == kStateNames[c]) {
            return static_cast<int>(c);
        }
    }
    return -1;
}

// El registro de correcciones vive junto al de eventos, con el sufijo .corr.
std::string corrections_path(const std::string &log_path) { return log_path + ".corr"; }

// Marca un evento como falso positivo: anexa al registro de correcciones un
// registro con el estado correcto que da el humano y el que predijo el modelo.
// La corrección alimentará el reentrenamiento (incremento 3) y anota el volcado.
int mark_false_positive(const std::string &log_path, uint64_t seq, const std::string &correct)
{
    const int correct_idx = state_index(correct);
    if (correct_idx < 0) {
        std::fprintf(stderr, "homepulse: estado desconocido '%s'. Estados:", correct.c_str());
        for (uint32_t c = 0; c < kClasses; ++c) {
            std::fprintf(stderr, " %.*s", static_cast<int>(kStateNames[c].size()),
                         kStateNames[c].data());
        }
        std::fprintf(stderr, "\n");
        return 2;
    }

    std::string error;
    auto log = persist::EventLog::open_readonly(log_path, error);
    if (!log) {
        std::fprintf(stderr, "homepulse: no se pudo abrir el registro: %s\n", error.c_str());
        return 1;
    }
    std::vector<persist::EventRecord> events(log->capacity());
    const size_t got = log->read_recent(events.data(), events.size());
    const persist::EventRecord *original = nullptr;
    for (size_t i = 0; i < got; ++i) {
        if (events[i].seq == seq) {
            original = &events[i];
            break;
        }
    }
    if (original == nullptr) {
        std::fprintf(stderr, "homepulse: el evento %llu no está en el registro\n",
                     static_cast<unsigned long long>(seq));
        return 1;
    }

    auto corr = persist::EventLog::open(corrections_path(log_path), 8192, error);
    if (!corr) {
        std::fprintf(stderr, "homepulse: no se pudo abrir las correcciones: %s\n", error.c_str());
        return 1;
    }
    persist::EventRecord c;
    c.wall_ns = realtime_ns();
    c.mono_ns = seq;                              // referencia al evento original
    c.state = static_cast<uint32_t>(correct_idx); // estado correcto (humano)
    c.prev_state = original->state;               // lo que predijo el modelo
    c.flags = persist::kFlagCorrection;
    corr->append(c);
    corr->flush_async();

    std::printf("marcado: evento %llu (el modelo dijo '%s') corregido a '%s'\n",
                static_cast<unsigned long long>(seq), state_label(original->state),
                state_label(static_cast<uint32_t>(correct_idx)));
    return 0;
}

// Vuelca un registro de eventos a texto, anotando los corregidos. Es el contrato
// de datos que consumirá la interfaz de la Beta 1; de momento, una tabla legible.
int dump_event_log(const std::string &path)
{
    std::string error;
    auto log = persist::EventLog::open_readonly(path, error);
    if (!log) {
        std::fprintf(stderr, "homepulse: no se pudo abrir el registro: %s\n", error.c_str());
        return 1;
    }
    std::vector<persist::EventRecord> events(log->capacity());
    const size_t got = log->read_recent(events.data(), events.size());

    // Correcciones, si las hay: mapa seq_original -> estado correcto (la última
    // corrección de un evento manda).
    std::vector<persist::EventRecord> corrections;
    std::string corr_error;
    if (auto corr = persist::EventLog::open_readonly(corrections_path(path), corr_error)) {
        corrections.resize(corr->capacity());
        const size_t n = corr->read_recent(corrections.data(), corrections.size());
        corrections.resize(n);
    }
    auto correction_for = [&](uint64_t seq) -> int {
        int corrected = -1;
        for (const persist::EventRecord &c : corrections) {
            if (c.mono_ns == seq) {
                corrected = static_cast<int>(c.state);
            }
        }
        return corrected;
    };

    std::printf("# registro %s: %zu eventos (de %llu totales, capacidad %llu), %zu correcciones\n",
                path.c_str(), got, static_cast<unsigned long long>(log->total_appended()),
                static_cast<unsigned long long>(log->capacity()), corrections.size());
    std::printf("# seq  hora                estado           conf  flags  correccion\n");
    for (size_t i = 0; i < got; ++i) {
        const persist::EventRecord &e = events[i];
        const std::time_t secs = static_cast<std::time_t>(e.wall_ns / 1000000000ULL);
        std::tm tm{};
        ::localtime_r(&secs, &tm);
        char when[32];
        std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tm);
        char flags[4] = {
            (e.flags & persist::kFlagTransition) ? 'T' : '.',
            (e.flags & persist::kFlagHeartbeat) ? 'H' : '.',
            (e.flags & persist::kFlagLowConfidence) ? '?' : '.',
            '\0',
        };
        const int corrected = correction_for(e.seq);
        char note[48] = "";
        if (corrected >= 0) {
            std::snprintf(note, sizeof(note), "-> %s", state_label(static_cast<uint32_t>(corrected)));
        }
        std::printf("%6llu  %s  %-15s  %.2f  %s   %s\n", static_cast<unsigned long long>(e.seq),
                    when, state_label(e.state), static_cast<double>(e.confidence), flags, note);
    }
    return 0;
}

// Cuenta correcciones por seq del evento original en el registro .corr.
size_t load_corrections(const std::string &log_path, std::vector<persist::EventRecord> &out)
{
    std::string error;
    auto corr = persist::EventLog::open_readonly(corrections_path(log_path), error);
    if (!corr) {
        out.clear();
        return 0;
    }
    out.resize(corr->capacity());
    const size_t n = corr->read_recent(out.data(), out.size());
    out.resize(n);
    return n;
}

// Captura ventanas de telemetría etiquetadas a un dataset, sin daemon ni
// inferencia: es la herramienta para reunir datos de entrenamiento del modelo
// real (capturar datos domésticos, etiquetar sesiones). El operador lanza la
// actividad -compilar, descargar, reposo…- y graba unos minutos con esa
// etiqueta. Reúne varias sesiones y luego entrena fuera de la Pi.
int record_dataset(const Options &options)
{
    const int label = state_index(options.record_label);
    if (label < 0) {
        std::fprintf(stderr, "homepulse: etiqueta desconocida '%s'. Estados:",
                     options.record_label.c_str());
        for (uint32_t c = 0; c < kClasses; ++c) {
            std::fprintf(stderr, " %.*s", static_cast<int>(kStateNames[c].size()),
                         kStateNames[c].data());
        }
        std::fprintf(stderr, "\n");
        return 2;
    }

    std::string error;
    auto dataset =
        persist::Dataset::create_or_append(options.record_path, kWindowSamples, kFeatures, kClasses, error);
    if (!dataset) {
        std::fprintf(stderr, "homepulse: no se pudo abrir el dataset: %s\n", error.c_str());
        return 1;
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    stream::SampleHistory history(kFeatures, kWindowSamples * 8);
    stream::WindowSpec spec;
    spec.count = kWindowSamples;
    spec.stride = 1; // una ventana por muestra nueva: máximo de datos
    stream::Windower windower(history, spec);

    Shared shared;
    shared.history = &history;
    std::thread capture(capture_loop, std::cref(options), std::ref(shared));

    std::printf("grabando '%s' en %s (%llu ventanas ya). Ctrl-C para parar.\n",
                state_label(static_cast<uint32_t>(label)), options.record_path.c_str(),
                static_cast<unsigned long long>(dataset->count()));

    const uint64_t start_ns = monotonic_ns();
    const uint64_t duration_ns = static_cast<uint64_t>(options.duration_s * 1e9);
    uint64_t recorded = 0;
    while (!g_stop.load(std::memory_order_acquire)) {
        if (duration_ns > 0 && monotonic_ns() - start_ns >= duration_ns) {
            break;
        }
        stream::WindowResult window;
        if (!windower.try_build(window)) {
            std::unique_lock<std::mutex> lock(shared.mutex);
            shared.cv.wait_for(lock, std::chrono::milliseconds(200));
            continue;
        }
        if (dataset->append(static_cast<uint32_t>(label), windower.tensor())) {
            ++recorded;
        }
    }

    g_stop.store(true, std::memory_order_release);
    shared.cv.notify_all();
    capture.join();
    std::printf("grabadas %llu ventanas de '%s'. Total en el dataset: %llu.\n",
                static_cast<unsigned long long>(recorded),
                state_label(static_cast<uint32_t>(label)),
                static_cast<unsigned long long>(dataset->count()));
    return 0;
}

// Describe un dataset: forma, total y reparto por etiqueta. Ayuda a ver si el
// entrenamiento tendrá clases equilibradas antes de gastar horas en él.
int dataset_info(const std::string &path)
{
    std::string error;
    auto ds = persist::Dataset::open_read(path, error);
    if (!ds) {
        std::fprintf(stderr, "homepulse: %s\n", error.c_str());
        return 1;
    }
    std::vector<uint64_t> per_label(kClasses, 0);
    std::vector<float> window(ds->window_floats());
    for (uint64_t i = 0; i < ds->count(); ++i) {
        uint32_t label = 0;
        if (ds->read(i, label, window.data()) && label < kClasses) {
            ++per_label[label];
        }
    }
    std::printf("dataset %s\n", path.c_str());
    std::printf("  ventana %ux%u, %u clases, %llu ejemplos\n", ds->window_samples(),
                ds->feature_count(), ds->classes(), static_cast<unsigned long long>(ds->count()));
    std::printf("  reparto por etiqueta:\n");
    for (uint32_t c = 0; c < kClasses; ++c) {
        std::printf("    %-15s %llu\n", state_label(c),
                    static_cast<unsigned long long>(per_label[c]));
    }
    return 0;
}

// Vista viva de la interfaz de Beta 1: compone la línea temporal del registro de
// eventos con las métricas del runtime del daemon. Es de solo lectura y fuera del
// camino crítico: consume eventos ya procesados, no participa de la inferencia.
int view_dashboard(const Options &options)
{
    std::string error;
    auto log = persist::EventLog::open_readonly(options.view_log, error);
    if (!log) {
        std::fprintf(stderr, "homepulse: no se pudo abrir el registro: %s\n", error.c_str());
        return 1;
    }

    // El daemon es opcional: sin él se muestra la línea temporal sin métricas.
    Client client;
    std::string connect_error;
    const bool have_daemon = client.connect(options.socket_path, connect_error);

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    std::vector<persist::EventRecord> events(log->capacity());
    std::vector<persist::EventRecord> corrections;
    const uint64_t refresh_ns = static_cast<uint64_t>(options.refresh_ms * 1e6);

    while (!g_stop.load(std::memory_order_acquire)) {
        const size_t got = log->read_recent(events.data(), events.size());
        const size_t n_corr = load_corrections(options.view_log, corrections);

        // Contadores de la ventana visible.
        uint64_t transitions = 0, low_conf = 0;
        for (size_t i = 0; i < got; ++i) {
            if (events[i].flags & persist::kFlagTransition) {
                ++transitions;
            }
            if (events[i].flags & persist::kFlagLowConfidence) {
                ++low_conf;
            }
        }

        std::printf("\033[2J\033[H"); // limpiar y al inicio
        std::time_t now = static_cast<std::time_t>(realtime_ns() / 1000000000ULL);
        std::tm tm{};
        ::localtime_r(&now, &tm);
        char clock[32];
        std::strftime(clock, sizeof(clock), "%Y-%m-%d %H:%M:%S", &tm);
        std::printf("HomePulse — %s\n", clock);
        std::printf("registro: %s   %llu eventos totales, %zu correcciones\n", options.view_log.c_str(),
                    static_cast<unsigned long long>(log->total_appended()), n_corr);

        if (got > 0) {
            const persist::EventRecord &cur = events[got - 1];
            std::printf("\nestado actual: %-15s  confianza %.2f%s\n", state_label(cur.state),
                        static_cast<double>(cur.confidence),
                        (cur.flags & persist::kFlagLowConfidence) ? "  (baja confianza)" : "");
        } else {
            std::printf("\nestado actual: (sin eventos aún)\n");
        }
        std::printf("visible: %zu eventos, %llu transiciones, %llu de baja confianza\n", got,
                    static_cast<unsigned long long>(transitions),
                    static_cast<unsigned long long>(low_conf));

        std::printf("\nlínea temporal (últimos):\n");
        const size_t show = got < 12 ? got : 12;
        for (size_t i = got - show; i < got; ++i) {
            const persist::EventRecord &e = events[i];
            const std::time_t secs = static_cast<std::time_t>(e.wall_ns / 1000000000ULL);
            std::tm etm{};
            ::localtime_r(&secs, &etm);
            char when[16];
            std::strftime(when, sizeof(when), "%H:%M:%S", &etm);
            int corrected = -1;
            for (const persist::EventRecord &c : corrections) {
                if (c.mono_ns == e.seq) {
                    corrected = static_cast<int>(c.state);
                }
            }
            std::printf("  %6llu  %s  %-15s  %.2f%s\n", static_cast<unsigned long long>(e.seq), when,
                        state_label(e.state), static_cast<double>(e.confidence),
                        corrected >= 0 ? "  -> corregido" : "");
        }

        std::printf("\nruntime (daemon):\n");
        if (have_daemon) {
            std::string m_error;
            if (auto m = client.query_metrics(m_error)) {
                const double uptime_s = static_cast<double>(m->uptime_ns) / 1e9;
                const double busy_s = static_cast<double>(m->busy_ns) / 1e9;
                std::printf("  clientes %u  sesiones %u  en vuelo %u  completados %llu\n",
                            m->clients_connected, m->sessions_open, m->in_flight_now,
                            static_cast<unsigned long long>(m->frames_completed));
                if (uptime_s > 0.0) {
                    std::printf("  throughput %.1f fps  ocupación NPU %.1f %%  uptime %.0f s\n",
                                static_cast<double>(m->frames_completed) / uptime_s,
                                100.0 * busy_s / uptime_s, uptime_s);
                }
            } else {
                std::printf("  (sin métricas: %s)\n", m_error.c_str());
            }
        } else {
            std::printf("  (daemon no disponible: %s)\n", connect_error.c_str());
        }

        std::printf("\nCtrl-C para salir. Marca un falso positivo con:\n"
                    "  homepulse --mark %s --event SEQ --correct ESTADO\n",
                    options.view_log.c_str());
        std::fflush(stdout);

        // Espera interrumpible: una señal corta el nanosleep y sale del bucle.
        timespec ts{static_cast<time_t>(refresh_ns / 1000000000ULL),
                    static_cast<long>(refresh_ns % 1000000000ULL)};
        ::nanosleep(&ts, nullptr);
    }
    std::printf("\n");
    return 0;
}

void print_usage(std::FILE *out)
{
    std::fprintf(out,
                 "HomePulse - clasificador de telemetria por p5hrtd\n\n"
                 "Uso: homepulse [opciones]\n\n"
                 "  --socket RUTA     Socket del daemon (/run/p5hrt/p5hrtd.sock).\n"
                 "  --model NOMBRE    Modelo a usar (vacio: el unico cargado).\n"
                 "  --fallback-model M  Modelo de refugio para el rollback (telemetry-v1).\n"
                 "  --no-health       Desactiva la vigilancia y el auto-rollback.\n"
                 "  --fail-burst N    Fallos/stalls consecutivos que disparan el fallback (5).\n"
                 "  --drift-factor K  Umbral de drift de latencia (0=off; p.ej. 4.0).\n"
                 "  --max-switches N  Tope de conmutaciones antes de latch (2).\n"
                 "  --switch-log R    Log de auditoria de rollbacks.\n"
                 "  SIGUSR1           Fuerza un rollback en caliente al fallback.\n"
                 "  --disable-source F  Apaga una fuente de telemetria (repetible):\n"
                 "                      cpu memory disk network process connections thermal.\n"
                 "  --log-path RUTA   Registra eventos clasificados en ese fichero.\n"
                 "  --log-capacity N  Eventos que retiene el registro (def. 131072).\n"
                 "  --dump-log RUTA   Vuelca los eventos de un registro y sale.\n"
                 "  --mark RUTA --event SEQ --correct ESTADO\n"
                 "                    Marca un evento como falso positivo y sale.\n"
                 "  --view RUTA       Vista viva: linea temporal + metricas del runtime.\n"
                 "  --refresh-ms N    Refresco de la vista viva (def. 1000).\n"
                 "  --record RUTA --label ESTADO\n"
                 "                    Captura ventanas etiquetadas a un dataset y sale\n"
                 "                    (con --duration; sin daemon). Datos de entrenamiento.\n"
                 "  --dataset-info RUTA  Describe un dataset (forma y reparto) y sale.\n"
                 "  --interval-ms N   Cadencia de captura en ms (100 = 10 Hz).\n"
                 "  --stress          Alimenta ventanas a maxima velocidad (estres del motor).\n"
                 "  --profile P       latency | balanced | throughput.\n"
                 "  --duration S      Segundos a ejecutar (0 = hasta Ctrl-C).\n"
                 "  --capture-cpu N   Fija el hilo de captura a un nucleo.\n"
                 "  --process-cpu N   Fija el hilo de proceso a un nucleo.\n"
                 "  -h, --help        Esta ayuda.\n");
}

// Abre (connect + open_session + chequeo de forma) un modelo del daemon y
// devuelve el cliente listo, o nullptr con `error`. Reinvocable: es la primitiva
// del hot-swap (Feature B) -destruir el Client viejo (RAII close, el daemon retira
// la sesion) y abrir uno nuevo con otro modelo, sin reiniciar proceso ni daemon-.
std::unique_ptr<Client> open_model(const std::string &socket, const std::string &model,
                                   uint32_t in_flight, std::string &error)
{
    auto client = std::make_unique<Client>();
    if (!client->connect(socket, error)) {
        return nullptr;
    }
    if (!client->open_session(in_flight + 1, in_flight, error, model)) {
        return nullptr;
    }
    const uint64_t expect_in = static_cast<uint64_t>(kWindowSamples) * kFeatures;
    if (client->input_size() != expect_in || client->output_size() != kClasses) {
        error = "modelo incompatible: entrada " + std::to_string(client->input_size()) +
                " salida " + std::to_string(client->output_size()) + " (esperado " +
                std::to_string(expect_in) + "/" + std::to_string(kClasses) + ")";
        return nullptr;
    }
    return client;
}

// Registra un rollback en dos sumideros: journald (stderr bajo systemd) y el log
// de auditoria (formato tipo cron-detect.txt), coherente con "metricas desde el
// primer prototipo".
void log_model_switch(const std::string &path, const std::string &from, const std::string &to,
                      const HealthMonitor &mon)
{
    const HealthMonitor::Reason r = mon.reason();
    std::fprintf(stderr,
                 "homepulse: ROLLBACK EN CALIENTE %s -> %s  (razon=%s, frame=%llu, "
                 "fallos_consec=%u, baseline=%llu us)\n",
                 from.c_str(), to.c_str(), reason_name(r),
                 static_cast<unsigned long long>(mon.frames()), mon.consecutive_fail(),
                 static_cast<unsigned long long>(mon.baseline_ns() / 1000));
    if (path.empty()) {
        return;
    }
    if (std::FILE *f = std::fopen(path.c_str(), "ae")) {
        std::fprintf(f, "wall=%lld from=%s to=%s reason=%s frame=%llu fails=%u\n",
                     static_cast<long long>(realtime_ns() / 1000000000LL), from.c_str(),
                     to.c_str(), reason_name(r),
                     static_cast<unsigned long long>(mon.frames()), mon.consecutive_fail());
        std::fclose(f);
    }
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
        } else if (arg == "--fallback-model") {
            options.fallback_model = next("--fallback-model");
        } else if (arg == "--no-health") {
            options.health = false;
        } else if (arg == "--fail-burst") {
            options.fail_burst = static_cast<uint32_t>(std::stoul(std::string(next("--fail-burst"))));
        } else if (arg == "--drift-factor") {
            options.drift_factor = std::stod(std::string(next("--drift-factor")));
        } else if (arg == "--max-switches") {
            options.max_switches = static_cast<uint32_t>(std::stoul(std::string(next("--max-switches"))));
        } else if (arg == "--switch-log") {
            options.switch_log = next("--switch-log");
        } else if (arg == "--disable-source") {
            const std::string_view name = next("--disable-source");
            if (!options.sources.disable_by_name(name)) {
                std::fprintf(stderr, "homepulse: fuente desconocida '%.*s'\n",
                             static_cast<int>(name.size()), name.data());
                return 2;
            }
        } else if (arg == "--log-path") {
            options.log_path = next("--log-path");
        } else if (arg == "--log-capacity") {
            options.log_capacity = std::stoull(std::string(next("--log-capacity")));
        } else if (arg == "--dump-log") {
            options.dump_log = next("--dump-log");
        } else if (arg == "--mark") {
            options.mark_log = next("--mark");
        } else if (arg == "--event") {
            options.mark_event = std::stoull(std::string(next("--event")));
        } else if (arg == "--correct") {
            options.mark_correct = next("--correct");
        } else if (arg == "--view") {
            options.view_log = next("--view");
        } else if (arg == "--refresh-ms") {
            options.refresh_ms = std::stod(std::string(next("--refresh-ms")));
        } else if (arg == "--record") {
            options.record_path = next("--record");
        } else if (arg == "--label") {
            options.record_label = next("--label");
        } else if (arg == "--dataset-info") {
            options.dataset_info = next("--dataset-info");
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

    // Modo volcado: leer un registro existente y salir, sin tocar el daemon.
    if (!options.dump_log.empty()) {
        return dump_event_log(options.dump_log);
    }
    // Modo marcado: registrar un falso positivo y salir.
    if (!options.mark_log.empty()) {
        if (options.mark_event == 0 || options.mark_correct.empty()) {
            std::fprintf(stderr, "homepulse: --mark requiere --event SEQ y --correct ESTADO\n");
            return 2;
        }
        return mark_false_positive(options.mark_log, options.mark_event, options.mark_correct);
    }
    // Modo vista: interfaz viva de solo lectura, sin clasificar.
    if (!options.view_log.empty()) {
        return view_dashboard(options);
    }
    // Modo información de dataset.
    if (!options.dataset_info.empty()) {
        return dataset_info(options.dataset_info);
    }
    // Modo grabación: captura datos de entrenamiento etiquetados, sin daemon.
    if (!options.record_path.empty()) {
        if (options.record_label.empty()) {
            std::fprintf(stderr, "homepulse: --record requiere --label ESTADO\n");
            return 2;
        }
        return record_dataset(options);
    }

    uint32_t stride = 1;
    uint32_t in_flight = 1;
    profile_params(options.profile, stride, in_flight);

    std::string error;
    auto client = open_model(options.socket_path, options.model, in_flight, error);
    if (!client) {
        std::fprintf(stderr, "homepulse: no se pudo abrir el modelo '%s': %s\n"
                             "  Arranca p5hrtd con los modelos de telemetria.\n",
                     options.model.empty() ? "(unico cargado)" : options.model.c_str(),
                     error.c_str());
        return 1;
    }
    // El nombre que pedimos (el cliente no puebla model().name en el handshake),
    // para saber de forma fiable si ya estamos en el fallback.
    std::string current_model = options.model;
    uint32_t model_switches = 0;

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGUSR1, handle_sigusr1); // rollback en caliente forzado por el operador

    // Historia con holgura amplia sobre la ventana, para que el productor no
    // lape al consumidor: 8x el tamaño de ventana.
    stream::SampleHistory history(kFeatures, kWindowSamples * 8);
    stream::WindowSpec spec;
    spec.count = kWindowSamples;
    spec.stride = stride;
    stream::Windower windower(history, spec);

    auto build_quant = [](const Client &c) {
        preprocess::QuantizeParams qp;
        qp.qp_scale = c.model().input_qp_scale;
        qp.qp_zp = c.model().input_qp_zp;
        qp.limvals_min = c.model().input_limvals_min;
        qp.limvals_max = c.model().input_limvals_max;
        return qp;
    };
    preprocess::QuantizeParams quant = build_quant(*client);
    auto quantizer = std::make_unique<preprocess::WindowQuantizer>(kFeatures, quant);
    quantizer->set_normalization(std::array<float, kFeatures>{}.data(), kFeatureScale.data());

    Shared shared;
    shared.history = &history;

    std::printf("HomePulse: perfil=%s  captura=%s  modelo=%s  qp_scale=%.5f qp_zp=%.1f\n",
                profile_name(options.profile), options.stress ? "estres" : "tiempo real",
                client->model().name.c_str(), quant.qp_scale, quant.qp_zp);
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

    // Registro de eventos, si se pidió. Se abre reusando su historia si el
    // fichero ya existe: HomePulse sobrevive a un reinicio sin perder lo anterior.
    std::unique_ptr<persist::EventLog> event_log;
    if (!options.log_path.empty()) {
        std::string log_error;
        event_log = persist::EventLog::open(options.log_path, options.log_capacity, log_error);
        if (!event_log) {
            std::fprintf(stderr, "homepulse: no se pudo abrir el registro %s: %s\n",
                         options.log_path.c_str(), log_error.c_str());
            return 1;
        }
        std::printf("registro de eventos: %s (capacidad %llu, ya %llu eventos)\n",
                    event_log->path().c_str(),
                    static_cast<unsigned long long>(event_log->capacity()),
                    static_cast<unsigned long long>(event_log->total_appended()));
    }

    StageStats stats(2000000);
    std::atomic<uint32_t> current_class{kClasses};
    uint64_t inferences = 0;
    uint64_t busy_ns = 0;
    const uint64_t start_ns = monotonic_ns();
    uint64_t last_status_ns = start_ns;
    // Estado del registro de eventos: se emite al cambiar de estado o cada
    // heartbeat, no en cada inferencia (a 10 Hz serían 864k eventos/día inútiles).
    uint32_t prev_state = kClasses; // kClasses = sin estado previo
    uint64_t last_event_ns = start_ns;
    constexpr uint64_t kEventHeartbeatNs = 1000000000ULL; // un latido por segundo
    constexpr float kLowConfidence = 0.10F;
    // Spin adaptativo al esperar la finalizacion: sondea ~la ventana de
    // inferencia antes de bloquear, para quitar la latencia de despertar del
    // eventfd (el tail p99 medido en Beta 2). A 10 Hz solo gira durante la espera
    // activa (~0.6% del periodo), luego duerme hasta la siguiente captura.
    constexpr uint32_t kCompletionSpinUs = 600;
    const uint64_t duration_ns = static_cast<uint64_t>(options.duration_s * 1e9);

    // Vigilancia de salud + auto-rollback en caliente (Feature B).
    HealthMonitor::Config hcfg;
    hcfg.fail_burst = options.fail_burst;
    hcfg.drift_factor = options.drift_factor;
    hcfg.drift_window = options.drift_window;
    HealthMonitor monitor(hcfg);
    if (options.health) {
        std::fprintf(stderr,
                     "homepulse: auto-rollback ON  modelo=%s -> fallback=%s  "
                     "(fail_burst=%u, drift-latencia=%s)\n",
                     current_model.c_str(), options.fallback_model.c_str(), options.fail_burst,
                     options.drift_factor > 0.0 ? "on" : "off");
    }

    int exit_code = 0; // != 0 si morimos sin runtime, para que systemd reinicie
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
        quantizer->quantize(windower.tensor(), client->input_buffer(0), kWindowSamples);
        const uint64_t enqueue_ns = monotonic_ns();

        stats.sample_age.add(window.built_at_ns - window.newest_sample_ns);
        stats.build.add(window.built_at_ns >= window.newest_sample_ns
                            ? prep_start - window.built_at_ns
                            : 0);
        stats.prep.add(enqueue_ns - prep_start);

        if (!client->submit(0, static_cast<uint32_t>(inferences), enqueue_ns)) {
            continue; // anillo lleno; en latency con in-flight 1 no deberia pasar
        }
        client->notify_daemon();

        Client::Completion completion;
        const bool got = client->wait_completion(completion, 5000, kCompletionSpinUs);
        const uint64_t received_ns = monotonic_ns();

        if (!got) {
            std::fprintf(stderr, "homepulse: el daemon no respondio a tiempo (frame malo)\n");
            monitor.ingest_bad();
            // Descartar una finalizacion tardia del frame que expiro, para que no
            // se atribuya al siguiente (se reescribe el slot 0 en la proxima vuelta).
            Client::Completion stale;
            while (client->try_receive(stale)) {
            }
        } else if (completion.ok()) {
            monitor.ingest_ok(completion.complete_ns - completion.submit_ns);
            const int cls = argmax_u8(client->output_buffer(0), kClasses);
            const auto state = static_cast<uint32_t>(cls);
            current_class.store(state, std::memory_order_relaxed);
            stats.queue.add(completion.submit_ns - completion.enqueue_ns);
            stats.inference.add(completion.complete_ns - completion.submit_ns);
            stats.response.add(received_ns - completion.complete_ns);
            stats.total.add(received_ns - window.newest_sample_ns);
            busy_ns += completion.complete_ns - completion.submit_ns;
            ++inferences;

            // Registrar el evento al cambiar de estado o en el latido periódico.
            const bool transition = state != prev_state;
            const uint64_t now_ns = monotonic_ns();
            const bool heartbeat = now_ns - last_event_ns >= kEventHeartbeatNs;
            if (event_log && (transition || heartbeat)) {
                const float confidence = top1_margin(client->output_buffer(0), kClasses);
                persist::EventRecord ev;
                ev.wall_ns = realtime_ns();
                ev.mono_ns = window.newest_sample_ns;
                ev.state = state;
                ev.prev_state = prev_state; // kClasses si es el primero
                ev.confidence = confidence;
                ev.flags = (transition ? persist::kFlagTransition : 0U) |
                           (heartbeat ? persist::kFlagHeartbeat : 0U) |
                           (confidence < kLowConfidence ? persist::kFlagLowConfidence : 0U);
                // Instantánea no sensible: la última fila cuantizada de la ventana
                // (la telemetría más reciente), truncada al hueco del registro.
                const uint8_t *last_row =
                    client->input_buffer(0) + static_cast<size_t>(kWindowSamples - 1) * kFeatures;
                const uint32_t copy = kFeatures < persist::kSnapshotFeatures
                                          ? kFeatures
                                          : persist::kSnapshotFeatures;
                std::memcpy(ev.snapshot, last_row, copy);
                event_log->append(ev);
                prev_state = state;
                last_event_ns = now_ns; // cualquier evento reinicia el latido
                if (heartbeat) {
                    event_log->flush_async(); // acota la pérdida ante un corte
                }
            }
        } else {
            monitor.ingest_bad(); // finalizacion no-ok: frame malo
        }

        // Auto-rollback en caliente (Feature B): si la salud del modelo se
        // deteriora (fallo/stall sostenido; drift si se activo), cambiar a
        // telemetry-v1 SIN reiniciar -destruir el Client y reabrir con el
        // fallback-. Flap-guard: como mucho max_switches, luego latch.
        const bool forced = g_force_fallback.exchange(false, std::memory_order_acq_rel);
        if (((options.health && monitor.verdict() == HealthMonitor::Verdict::Fallback) || forced)
            && current_model != options.fallback_model && model_switches < options.max_switches) {
            if (forced) {
                std::fprintf(stderr, "homepulse: rollback FORZADO por el operador (SIGUSR1)\n");
            }
            log_model_switch(options.switch_log, current_model, options.fallback_model, monitor);
            Client::Completion drain;
            while (client->try_receive(drain)) {
            } // drenar en vuelo (no-op en Latency in-flight 1)
            client.reset(); // RAII close -> el daemon retira la sesion tras in_flight()==0
            std::unique_ptr<Client> nc;
            std::string swerr;
            for (int attempt = 0; attempt < 5 && !nc; ++attempt) {
                nc = open_model(options.socket_path, options.fallback_model, in_flight, swerr);
                if (!nc) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                }
            }
            if (!nc) {
                std::fprintf(stderr, "homepulse: fallback a %s fallo tras reintentos: %s\n",
                             options.fallback_model.c_str(), swerr.c_str());
                exit_code = 2; // sin runtime -> salir con error (systemd Restart=on-failure)
                break;
            }
            client = std::move(nc);
            // Reconstruir el cuantizador si el qp del fallback difiere (v1 y dual
            // coinciden, pero un fallback arbitrario podria no): usar un qp erroneo
            // clasificaria en silencio con basura.
            preprocess::QuantizeParams nq = build_quant(*client);
            if (nq.qp_scale != quant.qp_scale || nq.qp_zp != quant.qp_zp ||
                nq.limvals_min != quant.limvals_min || nq.limvals_max != quant.limvals_max) {
                std::fprintf(stderr, "homepulse: qp del fallback distinto; reconstruyendo cuantizador\n");
                quant = nq;
                quantizer = std::make_unique<preprocess::WindowQuantizer>(kFeatures, quant);
                quantizer->set_normalization(std::array<float, kFeatures>{}.data(),
                                             kFeatureScale.data());
            }
            current_model = options.fallback_model;
            ++model_switches;
            monitor.reset_after_switch();
            std::fprintf(stderr, "homepulse: ahora sirviendo %s (switch %u/%u)\n",
                         current_model.c_str(), model_switches, options.max_switches);
            continue; // siguiente iteracion ya con el cliente nuevo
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
    return exit_code;
}
