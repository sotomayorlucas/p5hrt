#include "server.hpp"

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>

namespace {

p5hrt::daemon::Server *g_server = nullptr;

void handle_signal(int)
{
    if (g_server != nullptr) {
        g_server->request_stop();
    }
}

void print_usage(std::ostream &out)
{
    out << R"(p5hrtd - daemon de inferencia propietario del Hailo

Uso: p5hrtd --hef RUTA [opciones]

  --hef RUTA        Modelo a cargar. Obligatorio. MVP 1: una entrada, una salida.
  --socket RUTA     Socket de control (/run/p5hrt/p5hrtd.sock).
  --device ID       Dispositivo Hailo concreto. Por defecto, el primero.
  --affinity CPU    Fija el hilo de despacho a un nucleo.
  --mode OCTAL      Permisos del socket (0660).
  -h, --help        Esta ayuda.

Termina limpiamente con SIGINT o SIGTERM: para el hilo de despacho, drena los
trabajos en vuelo y suelta el Hailo.
)";
}

} // namespace

int main(int argc, char **argv)
{
    p5hrt::daemon::ServerOptions options;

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
        if (!next(value)) {
            std::cerr << "p5hrtd: " << argument << " necesita un valor\n";
            return 2;
        }
        if (argument == "--hef") {
            options.hef_path = value;
        } else if (argument == "--socket") {
            options.socket_path = value;
        } else if (argument == "--device") {
            options.device_id = value;
        } else if (argument == "--affinity") {
            options.dispatch_affinity_cpu = std::atoi(std::string(value).c_str());
        } else if (argument == "--mode") {
            options.socket_mode =
                static_cast<unsigned>(std::strtoul(std::string(value).c_str(), nullptr, 8));
        } else {
            std::cerr << "p5hrtd: argumento desconocido '" << argument << "'\n";
            print_usage(std::cerr);
            return 2;
        }
    }

    if (options.hef_path.empty()) {
        std::cerr << "p5hrtd: falta --hef\n";
        print_usage(std::cerr);
        return 2;
    }

    p5hrt::daemon::Server server(std::move(options));
    g_server = &server;

    struct sigaction action {};
    action.sa_handler = handle_signal;
    ::sigemptyset(&action.sa_mask);
    ::sigaction(SIGINT, &action, nullptr);
    ::sigaction(SIGTERM, &action, nullptr);
    // SIGPIPE se ignora: un cliente que muere a mitad de un envio no debe
    // tumbar el daemon. Los envios de control ya usan MSG_NOSIGNAL, pero mejor
    // cinturon y tirantes.
    ::signal(SIGPIPE, SIG_IGN);

    std::string error;
    const bool ok = server.run(error);
    g_server = nullptr;
    if (!ok) {
        std::cerr << "p5hrtd: " << error << "\n";
        return 1;
    }
    return 0;
}
