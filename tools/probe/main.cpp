#include "report.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void print_usage(std::ostream &out)
{
    out << R"(p5hrt-probe - informe reproducible de la plataforma

Uso: p5hrt-probe [opciones]

  --json                Salida JSON en lugar de texto legible.
  --output RUTA         Escribe el informe en RUTA en lugar de la salida estandar.
  --models DIR          Directorio donde buscar HEF. Repetible. Sustituye a las
                        rutas por defecto (/usr/share/hailo-models, ./models).
  --no-open             No abre el dispositivo Hailo; solo lo enumera. Util
                        cuando p5hrtd ya lo tiene tomado.
  --no-hef-inspect      No abre los HEF para leer formas y cuantizacion.
  -h, --help            Muestra esta ayuda.

Codigo de salida: 0 si no hay hallazgos de severidad error, 1 si los hay,
2 si los argumentos son invalidos.
)";
}

} // namespace

int main(int argc, char **argv)
{
    p5hrt::probe::Options options;

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if (argument == "-h" || argument == "--help") {
            print_usage(std::cout);
            return 0;
        }
        if (argument == "--json") {
            options.json = true;
        } else if (argument == "--no-open") {
            options.open_devices = false;
        } else if (argument == "--no-hef-inspect") {
            options.inspect_hefs = false;
        } else if (argument == "--models" || argument == "--output") {
            if (i + 1 >= argc) {
                std::cerr << "p5hrt-probe: " << argument << " necesita un valor\n";
                return 2;
            }
            if (argument == "--models") {
                options.hef_roots.emplace_back(argv[++i]);
            } else {
                options.output_path = argv[++i];
            }
        } else {
            std::cerr << "p5hrt-probe: argumento desconocido '" << argument << "'\n";
            print_usage(std::cerr);
            return 2;
        }
    }

    const p5hrt::probe::Report report = p5hrt::probe::collect(options);

    std::ofstream file;
    if (!options.output_path.empty()) {
        file.open(options.output_path, std::ios::trunc);
        if (!file) {
            std::cerr << "p5hrt-probe: no se pudo escribir en " << options.output_path << "\n";
            return 2;
        }
    }
    std::ostream &out = options.output_path.empty() ? std::cout : file;

    if (options.json) {
        p5hrt::probe::render_json(report, out);
    } else {
        p5hrt::probe::render_text(report, out);
    }

    return report.has_errors() ? 1 : 0;
}
