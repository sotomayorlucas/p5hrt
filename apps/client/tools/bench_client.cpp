// p5hrt-bench-client: mide el rendimiento a traves del daemon y comprueba que
// el resultado coincide byte a byte con la ejecucion directa.
//
// El criterio de MVP 1 es doble: sobrecarga pequena frente a p5hrt-direct, y
// resultado identico. Lo segundo se verifica con la misma huella FNV-1a que usa
// p5hrt-direct, sobre entradas generadas con el mismo relleno determinista. Por
// eso ambos comparten fill_deterministic y fnv1a: dos huellas iguales prueban
// resultados iguales.

#include "p5hrt/client.hpp"
#include "p5hrt/clock.hpp"
#include "p5hrt/stats.hpp"
#include "p5hrt/tensor_hash.hpp"

#include <ctime>

#include <charconv>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

#ifndef P5HRT_VERSION
#define P5HRT_VERSION "desconocida"
#endif
#ifndef P5HRT_GIT_COMMIT
#define P5HRT_GIT_COMMIT "unknown"
#endif

struct Options {
    std::string socket_path = "/run/p5hrt/p5hrtd.sock";
    size_t frames = 2000;
    double duration_seconds = 0.0;
    size_t warmup = 200;
    uint32_t in_flight = 3;
    uint32_t slots = 0; // 0: in_flight + 1
    uint64_t seed = 0x5EEDULL;
    unsigned timeout_ms = 5000;
    size_t max_samples = 2000000;
    std::string model;      // vacio: el unico modelo cargado
    uint32_t priority = 0;  // 0: la del manifiesto
    uint64_t gap_us = 0;    // pausa entre finalizacion y reenvio (cliente lento)
    uint32_t spin_us = 0;   // spin adaptativo antes de bloquear en la espera
    std::string dump_latencies; // vuelca las latencias e2e crudas (us) a un fichero
};

bool parse_size(std::string_view text, size_t &value)
{
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

struct Result {
    p5hrt::LatencySummary latency; // extremo a extremo, como lo ve el cliente
    p5hrt::LatencySummary device;  // encolado -> fin, dentro del daemon
    size_t completed = 0;
    size_t failed = 0;
    double wall_seconds = 0.0;
    double fps = 0.0;
    // Huella de una sola trama de salida. Todas deben coincidir, porque todos
    // los slots reciben la misma entrada; es directamente comparable con la
    // huella de p5hrt-direct.
    uint64_t fingerprint = 0;
    bool fingerprint_stable = true;
    bool fingerprint_seen = false;
};

// Un pase asincrono con `depth` trabajos en vuelo sobre el anillo del cliente.
// El anillo de slots libres garantiza que nunca hay dos envios sobre el mismo
// slot a la vez, que es lo que el daemon exige.
bool run_pass(p5hrt::Client &client, const Options &options, size_t frame_target,
              double duration_seconds, bool measure, Result &result, std::string &error)
{
    const uint32_t depth = options.in_flight;
    const uint32_t slots = client.granted_slots();

    // Todos los slots reciben la MISMA entrada determinista, con la misma
    // semilla que usa p5hrt-direct. Asi la salida de cada trama debe ser
    // identica, y su huella debe coincidir con la de la ejecucion directa. Se
    // escribe una sola vez: el camino de medicion no vuelve a tocar estos bytes.
    for (uint32_t slot = 0; slot < slots; ++slot) {
        p5hrt::fill_deterministic(client.input_buffer(slot),
                                  static_cast<size_t>(client.input_size()), options.seed);
    }

    p5hrt::LatencyRecorder latency(measure ? options.max_samples : 1);
    p5hrt::LatencyRecorder device(measure ? options.max_samples : 1);

    // Conjunto de slots libres, como pila. Empieza con los `depth` primeros.
    std::vector<uint32_t> free_slots;
    free_slots.reserve(depth);
    for (uint32_t slot = 0; slot < depth; ++slot) {
        free_slots.push_back(slot);
    }

    uint32_t sequence = 0;
    size_t launched = 0;
    size_t completed = 0;
    size_t failed = 0;
    uint64_t reference_fp = 0;
    bool fp_seen = false;
    bool fp_stable = true;

    const uint64_t start_ns = p5hrt::monotonic_ns();
    const uint64_t duration_ns = static_cast<uint64_t>(duration_seconds * 1e9);
    auto wants_more = [&]() {
        if (duration_ns > 0) {
            return p5hrt::monotonic_ns() - start_ns < duration_ns;
        }
        return launched < frame_target;
    };

    // enqueue_ns por sequence, para casar la finalizacion con su envio. El
    // anillo de secuencias es pequeno: como maximo depth pendientes.
    std::vector<uint64_t> enqueue_at(depth, 0);

    while (wants_more() || completed < launched) {
        // Lanzar mientras haya slots libres y trabajo pendiente.
        while (!free_slots.empty() && wants_more()) {
            const uint32_t slot = free_slots.back();
            const uint64_t now = p5hrt::monotonic_ns();
            enqueue_at[slot % depth] = now;
            // La entrada del slot ya esta escrita; solo se encola.
            if (!client.submit(slot, sequence, now)) {
                // Anillo de envio lleno: backpressure. Devuelve el slot y sal
                // del bucle de lanzamiento para cosechar antes de reintentar.
                break;
            }
            free_slots.pop_back();
            ++sequence;
            ++launched;
        }
        client.notify_daemon();

        if (completed >= launched && !wants_more()) {
            break;
        }

        p5hrt::Client::Completion completion;
        if (!client.wait_completion(completion, static_cast<int>(options.timeout_ms),
                                    options.spin_us)) {
            error = "tiempo de espera agotado esperando una finalizacion; el daemon no responde";
            return false;
        }

        const uint64_t received_ns = p5hrt::monotonic_ns();
        if (completion.ok()) {
            ++completed;
            if (measure) {
                latency.add(received_ns - completion.enqueue_ns);
                device.add(completion.complete_ns - completion.enqueue_ns);
                // Huella de esta trama, calculada desde el mismo punto de
                // partida que p5hrt-direct. Como la entrada es identica en todas
                // las tramas, todas deben dar la misma huella; si una difiere,
                // el daemon corrompio un resultado.
                const uint64_t frame_fp =
                    p5hrt::fnv1a(client.output_buffer(completion.slot),
                                 static_cast<size_t>(client.output_size()));
                if (!fp_seen) {
                    reference_fp = frame_fp;
                    fp_seen = true;
                } else if (frame_fp != reference_fp) {
                    fp_stable = false;
                }
            }
        } else {
            ++failed;
        }
        free_slots.push_back(completion.slot);

        // Cliente lento simulado: pausa entre finalización y reenvío. Sirve para
        // demostrar que un cliente lento no bloquea a los demás.
        if (options.gap_us > 0) {
            timespec pause{0, static_cast<long>(options.gap_us) * 1000};
            ::nanosleep(&pause, nullptr);
        }
    }

    const uint64_t elapsed = p5hrt::monotonic_ns() - start_ns;
    result.wall_seconds = static_cast<double>(elapsed) / 1e9;
    result.completed = completed;
    result.failed = failed;
    result.fps = result.wall_seconds > 0.0 ? static_cast<double>(completed) / result.wall_seconds
                                           : 0.0;
    if (measure) {
        // Volcar las latencias crudas (us) antes de summarize, que ordena en sitio.
        if (!options.dump_latencies.empty()) {
            if (std::FILE *f = std::fopen(options.dump_latencies.c_str(), "we")) {
                for (uint64_t ns : latency.samples()) {
                    std::fprintf(f, "%.2f\n", static_cast<double>(ns) / 1000.0);
                }
                std::fclose(f);
            }
        }
        result.latency = latency.summarize();
        result.device = device.summarize();
        result.fingerprint = reference_fp;
        result.fingerprint_stable = fp_stable;
        result.fingerprint_seen = fp_seen;
    }
    return true;
}

void print_usage(std::ostream &out)
{
    out << R"(p5hrt-bench-client - rendimiento a traves del daemon p5hrtd

Uso: p5hrt-bench-client [opciones]

  --socket RUTA     Socket de control (/run/p5hrt/p5hrtd.sock).
  --frames N        Fotogramas medidos (2000).
  --duration SEG    Mide por tiempo en lugar de por fotogramas.
  --warmup N        Fotogramas de calentamiento (200).
  --in-flight N     Trabajos en vuelo (3).
  --slots N         Slots del segmento (in-flight + 1).
  --json            Salida JSON.
  -h, --help        Esta ayuda.

Imprime la huella FNV-1a de la salida, comparable con la de p5hrt-direct para
el mismo modelo: si coinciden, el daemon produce el mismo resultado que la
ejecucion directa.
)";
}

} // namespace

int main(int argc, char **argv)
{
    Options options;
    bool json = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if (argument == "-h" || argument == "--help") {
            print_usage(std::cout);
            return 0;
        }
        if (argument == "--json") {
            json = true;
            continue;
        }
        if (i + 1 >= argc) {
            std::cerr << "p5hrt-bench-client: " << argument << " necesita un valor\n";
            return 2;
        }
        const std::string_view value = argv[++i];
        if (argument == "--socket") {
            options.socket_path = value;
        } else if (argument == "--model") {
            options.model = value;
        } else if (argument == "--priority") {
            options.priority = static_cast<uint32_t>(std::stoul(std::string(value)));
        } else if (argument == "--gap-us") {
            options.gap_us = std::stoull(std::string(value));
        } else if (argument == "--spin-us") {
            options.spin_us = static_cast<uint32_t>(std::stoul(std::string(value)));
        } else if (argument == "--dump-latencies") {
            options.dump_latencies = value;
        } else if (argument == "--duration") {
            options.duration_seconds = std::stod(std::string(value));
        } else if (argument == "--in-flight" || argument == "--slots" || argument == "--frames" ||
                   argument == "--warmup") {
            size_t number = 0;
            if (!parse_size(value, number)) {
                std::cerr << "p5hrt-bench-client: valor invalido para " << argument << "\n";
                return 2;
            }
            if (argument == "--in-flight") {
                options.in_flight = static_cast<uint32_t>(number);
            } else if (argument == "--slots") {
                options.slots = static_cast<uint32_t>(number);
            } else if (argument == "--frames") {
                options.frames = number;
            } else {
                options.warmup = number;
            }
        } else {
            std::cerr << "p5hrt-bench-client: argumento desconocido '" << argument << "'\n";
            return 2;
        }
    }

    if (options.in_flight == 0) {
        std::cerr << "p5hrt-bench-client: --in-flight debe ser mayor que cero\n";
        return 2;
    }
    if (options.slots == 0) {
        options.slots = options.in_flight + 1;
    }

    p5hrt::Client client;
    std::string error;
    if (!client.connect(options.socket_path, error)) {
        std::cerr << "p5hrt-bench-client: no se pudo conectar: " << error << "\n";
        return 1;
    }
    if (!client.open_session(options.slots, options.in_flight, error, options.model,
                             static_cast<uint8_t>(options.priority))) {
        std::cerr << "p5hrt-bench-client: no se pudo abrir la sesion: " << error << "\n";
        return 1;
    }

    if (options.in_flight > client.granted_in_flight()) {
        options.in_flight = client.granted_in_flight();
    }

    Result warmup;
    if (options.warmup > 0 &&
        !run_pass(client, options, options.warmup, 0.0, false, warmup, error)) {
        std::cerr << "p5hrt-bench-client: calentamiento fallo: " << error << "\n";
        return 1;
    }

    Result result;
    if (!run_pass(client, options, options.frames, options.duration_seconds, true, result, error)) {
        std::cerr << "p5hrt-bench-client: " << error << "\n";
        return 1;
    }

    if (json) {
        std::printf("{\n");
        std::printf("  \"version\": \"%s\",\n", P5HRT_VERSION);
        std::printf("  \"git_commit\": \"%s\",\n", P5HRT_GIT_COMMIT);
        std::printf("  \"in_flight\": %u,\n", options.in_flight);
        std::printf("  \"frames\": %zu,\n", result.completed);
        std::printf("  \"failed\": %zu,\n", result.failed);
        std::printf("  \"fps\": %.1f,\n", result.fps);
        std::printf("  \"latency_us\": {\"p50\": %.1f, \"p90\": %.1f, \"p95\": %.1f, \"p99\": %.1f, "
                    "\"max\": %.1f},\n",
                    result.latency.p50_us, result.latency.p90_us, result.latency.p95_us,
                    result.latency.p99_us, result.latency.max_us);
        std::printf("  \"device_us\": {\"p50\": %.1f, \"p99\": %.1f},\n", result.device.p50_us,
                    result.device.p99_us);
        std::printf("  \"fingerprint\": \"%016llx\"\n",
                    static_cast<unsigned long long>(result.fingerprint));
        std::printf("}\n");
    } else {
        std::printf("p5hrt-bench-client %s (%s)\n\n", P5HRT_VERSION, P5HRT_GIT_COMMIT);
        std::printf("modelo             %s\n", client.model().name.c_str());
        std::printf("en vuelo           %u\n", options.in_flight);
        std::printf("fotogramas         %zu (%zu fallidos)\n", result.completed, result.failed);
        std::printf("throughput         %.1f fps\n", result.fps);
        std::printf("latencia e2e (us)  p50 %.1f  p90 %.1f  p95 %.1f  p99 %.1f  max %.1f\n",
                    result.latency.p50_us, result.latency.p90_us, result.latency.p95_us,
                    result.latency.p99_us, result.latency.max_us);
        std::printf("latencia daemon    p50 %.1f  p90 %.1f  p99 %.1f  max %.1f  (encolado -> fin)\n",
                    result.device.p50_us, result.device.p90_us, result.device.p99_us,
                    result.device.max_us);
        std::printf("huella de salida   %016llx  %s\n",
                    static_cast<unsigned long long>(result.fingerprint),
                    result.fingerprint_stable ? "(estable en todas las tramas)"
                                              : "(INESTABLE: alguna trama difiere)");
        std::printf("\nCompara la huella con la de p5hrt-direct sobre el mismo modelo y semilla:\n");
        std::printf("deben coincidir byte a byte.\n");
    }

    return (result.failed > 0 || !result.fingerprint_stable) ? 1 : 0;
}
