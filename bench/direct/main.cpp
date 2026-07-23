#include "harness.hpp"

#include <charconv>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {

void print_usage(std::ostream &out)
{
    out << R"(p5hrt-direct - ejecuta un HEF por HailoRT sin capas intermedias

Uso: p5hrt-direct --hef RUTA [opciones]

Modelo y dispositivo
  --hef RUTA            HEF a ejecutar. Obligatorio.
  --device ID           Dispositivo concreto (BDF). Por defecto, el primero.
  --batch N             Tamano de batch. Por defecto, el del modelo.

Carga
  --frames N            Fotogramas medidos por fase (500).
  --duration SEG        Mide por tiempo en lugar de por fotogramas. Se aplica
                        a cada fase por separado.
  --warmup N            Fotogramas de calentamiento por fase (50).
  --in-flight LISTA     Profundidades asincronas separadas por comas (1,2,4,8,16).
  --max-samples N       Latencias guardadas por fase (1000000). Por encima de
                        esa cifra los percentiles solo describen el principio
                        de la tanda, y el informe lo avisa.
  --sync-only           Solo la fase sincrona.
  --async-only          Solo las fases asincronas.

Experimentos de MVP 0
  --unaligned           Buffers sin alinear a pagina.
  --no-dma-map          Sin mapear los buffers para DMA por adelantado.
  --no-prefault         No pre-toca las paginas: primer acceso en frio.
  --scheduler           Activa el planificador de HailoRT.
  --hw-latency          Mide la latencia dentro del Hailo.
  --affinity CPU        Fija el hilo que lanza a un nucleo.

Salida
  --json                La salida estandar es JSON en lugar de texto.
  --output RUTA         Escribe esa salida en RUTA.
  --json-output RUTA    Escribe ademas el JSON en RUTA. Permite guardar los dos
                        formatos de una misma ejecucion, que es lo que hace
                        falta para una linea base coherente.
  -h, --help            Esta ayuda.

Codigo de salida: 0 si todas las fases terminaron bien, 1 si alguna fallo,
2 si los argumentos son invalidos o el modelo no se pudo cargar.
)";
}

bool parse_size(std::string_view text, size_t &value)
{
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool parse_in_flight(std::string_view text, std::vector<size_t> &depths)
{
    depths.clear();
    size_t start = 0;
    while (start <= text.size()) {
        const size_t comma = text.find(',', start);
        const std::string_view item =
            text.substr(start, comma == std::string_view::npos ? std::string_view::npos
                                                               : comma - start);
        size_t depth = 0;
        if (item.empty() || !parse_size(item, depth) || depth == 0) {
            return false;
        }
        depths.push_back(depth);
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return !depths.empty();
}

} // namespace

int main(int argc, char **argv)
{
    p5hrt::direct::RunOptions options;
    std::string output_path;
    std::string json_output_path;
    bool json = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        auto next = [&](std::string_view &value) {
            if (i + 1 >= argc) {
                return false;
            }
            value = argv[++i];
            return true;
        };
        std::string_view value;

        if (argument == "-h" || argument == "--help") {
            print_usage(std::cout);
            return 0;
        }
        if (argument == "--sync-only") {
            options.run_async = false;
        } else if (argument == "--async-only") {
            options.run_sync = false;
        } else if (argument == "--unaligned") {
            options.aligned_buffers = false;
        } else if (argument == "--no-dma-map") {
            options.dma_map = false;
        } else if (argument == "--no-prefault") {
            options.prefault = false;
        } else if (argument == "--scheduler") {
            options.use_scheduler = true;
        } else if (argument == "--hw-latency") {
            options.measure_hw_latency = true;
        } else if (argument == "--json") {
            json = true;
        } else if (argument == "--hef") {
            if (!next(value)) {
                std::cerr << "p5hrt-direct: --hef necesita una ruta\n";
                return 2;
            }
            options.hef_path = value;
        } else if (argument == "--device") {
            if (!next(value)) {
                std::cerr << "p5hrt-direct: --device necesita un identificador\n";
                return 2;
            }
            options.device_id = value;
        } else if (argument == "--output") {
            if (!next(value)) {
                std::cerr << "p5hrt-direct: --output necesita una ruta\n";
                return 2;
            }
            output_path = value;
        } else if (argument == "--json-output") {
            if (!next(value)) {
                std::cerr << "p5hrt-direct: --json-output necesita una ruta\n";
                return 2;
            }
            json_output_path = value;
        } else if (argument == "--frames" || argument == "--warmup" || argument == "--batch" ||
                   argument == "--affinity" || argument == "--duration" ||
                   argument == "--in-flight" || argument == "--max-samples") {
            if (!next(value)) {
                std::cerr << "p5hrt-direct: " << argument << " necesita un valor\n";
                return 2;
            }
            if (argument == "--in-flight") {
                if (!parse_in_flight(value, options.in_flight)) {
                    std::cerr << "p5hrt-direct: lista de profundidades invalida: " << value << "\n";
                    return 2;
                }
                continue;
            }
            if (argument == "--duration") {
                try {
                    options.duration_seconds = std::stod(std::string(value));
                } catch (const std::exception &) {
                    std::cerr << "p5hrt-direct: duracion invalida: " << value << "\n";
                    return 2;
                }
                continue;
            }
            size_t number = 0;
            if (!parse_size(value, number)) {
                std::cerr << "p5hrt-direct: valor invalido para " << argument << ": " << value
                          << "\n";
                return 2;
            }
            if (argument == "--frames") {
                options.frames = number;
            } else if (argument == "--warmup") {
                options.warmup_frames = number;
            } else if (argument == "--batch") {
                options.batch_size = static_cast<uint16_t>(number);
            } else if (argument == "--max-samples") {
                if (number == 0) {
                    std::cerr << "p5hrt-direct: --max-samples debe ser mayor que cero\n";
                    return 2;
                }
                options.max_samples = number;
            } else {
                options.affinity_cpu = static_cast<int>(number);
            }
        } else {
            std::cerr << "p5hrt-direct: argumento desconocido '" << argument << "'\n";
            print_usage(std::cerr);
            return 2;
        }
    }

    if (options.hef_path.empty()) {
        std::cerr << "p5hrt-direct: falta --hef\n";
        print_usage(std::cerr);
        return 2;
    }
    if (!options.run_sync && !options.run_async) {
        std::cerr << "p5hrt-direct: --sync-only y --async-only se excluyen\n";
        return 2;
    }

    p5hrt::direct::RunReport report;
    std::string fatal_error;
    if (!p5hrt::direct::run(options, report, fatal_error)) {
        std::cerr << "p5hrt-direct: " << fatal_error << "\n";
        return 2;
    }

    std::ofstream file;
    if (!output_path.empty()) {
        file.open(output_path, std::ios::trunc);
        if (!file) {
            std::cerr << "p5hrt-direct: no se pudo escribir en " << output_path << "\n";
            return 2;
        }
    }
    std::ostream &out = output_path.empty() ? std::cout : file;

    if (json) {
        p5hrt::direct::render_json(report, out);
    } else {
        p5hrt::direct::render_text(report, out);
    }

    if (!json_output_path.empty()) {
        std::ofstream json_file(json_output_path, std::ios::trunc);
        if (!json_file) {
            std::cerr << "p5hrt-direct: no se pudo escribir en " << json_output_path << "\n";
            return 2;
        }
        p5hrt::direct::render_json(report, json_file);
    }

    return report.has_errors() ? 1 : 0;
}
