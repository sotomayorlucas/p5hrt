#include "p5hrt/client.hpp"

#include <cstdio>
#include <iostream>
#include <string>
#include <string_view>

namespace {

void print_usage(std::ostream &out)
{
    out << R"(p5hrtctl - inspeccion del daemon p5hrtd

Uso: p5hrtctl [--socket RUTA] ORDEN

Ordenes:
  info       Modelo cargado y limites de la sesion.
  metrics    Contadores del runtime.
  traces     Trazas recientes: sigue cada muestra de la captura al resultado.

  --socket RUTA   Socket de control (/run/p5hrt/p5hrtd.sock).
)";
}

int do_info(p5hrt::Client &client)
{
    const p5hrt::Client::ModelInfo &model = client.model();
    std::printf("modelo            %s\n", model.name.empty() ? "(sin sesion abierta)" : model.name.c_str());
    std::printf("entrada por fot.  %llu bytes\n",
                static_cast<unsigned long long>(model.input_bytes_per_frame));
    std::printf("salida por fot.   %llu bytes\n",
                static_cast<unsigned long long>(model.output_bytes_per_frame));
    std::printf("slots maximos     %u\n", model.max_slots);
    std::printf("en vuelo maximos  %u\n", model.max_in_flight);
    return 0;
}

int do_metrics(p5hrt::Client &client)
{
    std::string error;
    auto metrics = client.query_metrics(error);
    if (!metrics) {
        std::fprintf(stderr, "p5hrtctl: %s\n", error.c_str());
        return 1;
    }
    const double uptime_s = static_cast<double>(metrics->uptime_ns) / 1e9;
    const double busy_s = static_cast<double>(metrics->busy_ns) / 1e9;
    std::printf("clientes          %u\n", metrics->clients_connected);
    std::printf("sesiones          %u\n", metrics->sessions_open);
    std::printf("enviados          %llu\n",
                static_cast<unsigned long long>(metrics->frames_submitted));
    std::printf("completados       %llu\n",
                static_cast<unsigned long long>(metrics->frames_completed));
    std::printf("fallidos          %llu\n",
                static_cast<unsigned long long>(metrics->frames_failed));
    std::printf("en vuelo ahora    %u\n", metrics->in_flight_now);
    std::printf("cola de envio     %u\n", metrics->submit_queue_depth);
    std::printf("desborde envio    %llu\n",
                static_cast<unsigned long long>(metrics->submit_overflow));
    std::printf("desborde fin      %llu\n",
                static_cast<unsigned long long>(metrics->complete_overflow));
    std::printf("uptime            %.1f s\n", uptime_s);
    if (metrics->frames_completed > 0 && uptime_s > 0.0) {
        std::printf("throughput medio  %.1f fps\n",
                    static_cast<double>(metrics->frames_completed) / uptime_s);
        std::printf("ocupacion NPU     %.1f %%\n", 100.0 * busy_s / uptime_s);
    }
    auto us = [](uint64_t ns) { return static_cast<double>(ns) / 1000.0; };
    std::printf("RSS daemon        %llu kB\n", static_cast<unsigned long long>(metrics->rss_kb));
    std::printf("latencia total    p50 %.0f  p90 %.0f  p99 %.0f  max %.0f us  (captura->fin)\n",
                us(metrics->total_p50_ns), us(metrics->total_p90_ns), us(metrics->total_p99_ns),
                us(metrics->total_max_ns));
    std::printf("latencia NPU      p50 %.0f  p99 %.0f us\n", us(metrics->inference_p50_ns),
                us(metrics->inference_p99_ns));
    return 0;
}

int do_traces(p5hrt::Client &client)
{
    std::string error;
    auto traces = client.query_traces(error);
    if (!traces) {
        std::fprintf(stderr, "p5hrtctl: %s\n", error.c_str());
        return 1;
    }
    if (traces->empty()) {
        std::printf("(sin trazas todavia)\n");
        return 0;
    }
    std::printf("%-12s %-8s %-7s %-4s  %8s %10s %10s\n", "solicitud", "cliente", "modelo",
                "pri", "cola_us", "inf_us", "total_us");
    for (const p5hrt::Client::Trace &t : *traces) {
        std::printf("%-12llu %-8u %-7u %-4u  %8llu %10llu %10llu%s\n",
                    (unsigned long long)t.request_id, t.client_id, t.model_id, t.priority,
                    (unsigned long long)(t.queue_ns / 1000), (unsigned long long)(t.inference_ns / 1000),
                    (unsigned long long)(t.total_ns / 1000), t.status == 0 ? "" : "  [ERROR]");
    }
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    std::string socket_path = "/run/p5hrt/p5hrtd.sock";
    std::string command;

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if (argument == "-h" || argument == "--help") {
            print_usage(std::cout);
            return 0;
        }
        if (argument == "--socket") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "p5hrtctl: --socket necesita una ruta\n");
                return 2;
            }
            socket_path = argv[++i];
        } else if (command.empty()) {
            command = argument;
        } else {
            std::fprintf(stderr, "p5hrtctl: argumento inesperado '%.*s'\n",
                         static_cast<int>(argument.size()), argument.data());
            return 2;
        }
    }

    if (command.empty()) {
        print_usage(std::cerr);
        return 2;
    }

    p5hrt::Client client;
    std::string error;
    if (!client.connect(socket_path, error)) {
        std::fprintf(stderr, "p5hrtctl: no se pudo conectar: %s\n", error.c_str());
        return 1;
    }

    if (command == "info") {
        return do_info(client);
    }
    if (command == "metrics") {
        return do_metrics(client);
    }
    if (command == "traces") {
        return do_traces(client);
    }
    std::fprintf(stderr, "p5hrtctl: orden desconocida '%s'\n", command.c_str());
    print_usage(std::cerr);
    return 2;
}
