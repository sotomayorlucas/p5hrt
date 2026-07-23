#include "suite.hpp"

#include <charconv>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {

void print_usage(std::ostream &out)
{
    out << R"(p5hrt-bench - banco de medicion sobre ejecucion directa

Recorre una matriz de configuraciones y repite cada celda varias veces, para
que la variacion entre ejecuciones sea un dato del informe y no una sorpresa.

Uso: p5hrt-bench --hef RUTA [opciones]

Matriz
  --hef RUTA            HEF a medir. Obligatorio.
  --in-flight LISTA     Profundidades asincronas (1,2,3,4).
  --preprocess LISTA    Pasadas de preprocesamiento simulado por fotograma (0).
                        Barrer 0,1,2,4,8 localiza donde el host empieza a
                        limitar al Hailo.
  --repeat N            Repeticiones por celda (3).
  --with-sync           Anade una celda sincrona por nivel de preprocesamiento.

Carga
  --frames N            Fotogramas medidos por ejecucion (800).
  --duration SEG        Mide por tiempo en lugar de por fotogramas.
  --warmup N            Fotogramas de calentamiento (150).
  --burst N             Envia N fotogramas seguidos y luego pausa.
  --burst-gap US        Pausa entre rafagas, en microsegundos.

Entorno
  --device ID           Dispositivo concreto.
  --batch N             Tamano de batch.
  --affinity CPU        Fija el hilo que lanza a un nucleo.
  --no-hw-latency       No mide la latencia interna del Hailo.
  --max-samples N       Latencias guardadas por ejecucion (1000000).

Salida
  --json                La salida estandar es JSON en lugar de texto.
  --output RUTA         Escribe esa salida en RUTA.
  --json-output RUTA    Escribe ademas el JSON en RUTA.
  --quiet               No imprime el progreso por celda.
  -h, --help            Esta ayuda.

Codigo de salida: 0 si todas las celdas completaron sus repeticiones, 1 si
alguna fallo, 2 si los argumentos son invalidos o el modelo no se pudo cargar.
)";
}

bool parse_size(std::string_view text, size_t &value)
{
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool parse_list(std::string_view text, std::vector<size_t> &values, bool allow_zero)
{
    values.clear();
    size_t start = 0;
    while (start <= text.size()) {
        const size_t comma = text.find(',', start);
        const std::string_view item = text.substr(
            start, comma == std::string_view::npos ? std::string_view::npos : comma - start);
        size_t value = 0;
        if (item.empty() || !parse_size(item, value) || (value == 0 && !allow_zero)) {
            return false;
        }
        values.push_back(value);
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return !values.empty();
}

} // namespace

int main(int argc, char **argv)
{
    p5hrt::suite::SuiteOptions options;
    std::string output_path;
    std::string json_output_path;
    bool json = false;
    bool quiet = false;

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
        if (argument == "--with-sync") {
            options.include_sync = true;
            continue;
        }
        if (argument == "--no-hw-latency") {
            options.measure_hw_latency = false;
            continue;
        }
        if (argument == "--json") {
            json = true;
            continue;
        }
        if (argument == "--quiet") {
            quiet = true;
            continue;
        }

        if (!next(value)) {
            std::cerr << "p5hrt-bench: " << argument << " necesita un valor\n";
            return 2;
        }

        if (argument == "--hef") {
            options.hef_path = value;
        } else if (argument == "--device") {
            options.device_id = value;
        } else if (argument == "--output") {
            output_path = value;
        } else if (argument == "--json-output") {
            json_output_path = value;
        } else if (argument == "--in-flight") {
            if (!parse_list(value, options.in_flight, false)) {
                std::cerr << "p5hrt-bench: lista de profundidades invalida: " << value << "\n";
                return 2;
            }
        } else if (argument == "--preprocess") {
            if (!parse_list(value, options.preprocess_passes, true)) {
                std::cerr << "p5hrt-bench: lista de pasadas invalida: " << value << "\n";
                return 2;
            }
        } else if (argument == "--duration" || argument == "--burst-gap") {
            double number = 0.0;
            try {
                number = std::stod(std::string(value));
            } catch (const std::exception &) {
                std::cerr << "p5hrt-bench: valor invalido para " << argument << ": " << value
                          << "\n";
                return 2;
            }
            if (argument == "--duration") {
                options.duration_seconds = number;
            } else {
                options.burst_gap_us = number;
            }
        } else {
            size_t number = 0;
            if (!parse_size(value, number)) {
                std::cerr << "p5hrt-bench: valor invalido para " << argument << ": " << value
                          << "\n";
                return 2;
            }
            if (argument == "--repeat") {
                if (number == 0) {
                    std::cerr << "p5hrt-bench: --repeat debe ser mayor que cero\n";
                    return 2;
                }
                options.repeat = number;
            } else if (argument == "--frames") {
                options.frames = number;
            } else if (argument == "--warmup") {
                options.warmup_frames = number;
            } else if (argument == "--burst") {
                options.burst_frames = number;
            } else if (argument == "--batch") {
                options.batch_size = static_cast<uint16_t>(number);
            } else if (argument == "--affinity") {
                options.affinity_cpu = static_cast<int>(number);
            } else if (argument == "--max-samples") {
                if (number == 0) {
                    std::cerr << "p5hrt-bench: --max-samples debe ser mayor que cero\n";
                    return 2;
                }
                options.max_samples = number;
            } else {
                std::cerr << "p5hrt-bench: argumento desconocido '" << argument << "'\n";
                print_usage(std::cerr);
                return 2;
            }
        }
    }

    if (options.hef_path.empty()) {
        std::cerr << "p5hrt-bench: falta --hef\n";
        print_usage(std::cerr);
        return 2;
    }
    if (options.burst_frames > 0 && options.burst_gap_us <= 0.0) {
        std::cerr << "p5hrt-bench: --burst necesita --burst-gap mayor que cero\n";
        return 2;
    }

    const size_t cells = options.preprocess_passes.size() *
                         (options.in_flight.size() + (options.include_sync ? 1 : 0));
    if (!quiet) {
        std::cerr << "p5hrt-bench: " << cells << " celdas x " << options.repeat
                  << " repeticiones = " << cells * options.repeat << " ejecuciones\n";
    }

    p5hrt::suite::SuiteReport report;
    std::string fatal_error;
    if (!p5hrt::suite::run(options, report, fatal_error, quiet ? nullptr : &std::cerr)) {
        std::cerr << "p5hrt-bench: " << fatal_error << "\n";
        return 2;
    }

    std::ofstream file;
    if (!output_path.empty()) {
        file.open(output_path, std::ios::trunc);
        if (!file) {
            std::cerr << "p5hrt-bench: no se pudo escribir en " << output_path << "\n";
            return 2;
        }
    }
    std::ostream &out = output_path.empty() ? std::cout : file;

    if (json) {
        p5hrt::suite::render_json(report, out);
    } else {
        p5hrt::suite::render_text(report, out);
    }

    if (!json_output_path.empty()) {
        std::ofstream json_file(json_output_path, std::ios::trunc);
        if (!json_file) {
            std::cerr << "p5hrt-bench: no se pudo escribir en " << json_output_path << "\n";
            return 2;
        }
        p5hrt::suite::render_json(report, json_file);
    }

    return report.has_errors() ? 1 : 0;
}
