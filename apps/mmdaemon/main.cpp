#include "mm_server.hpp"

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>

namespace {
p5hrt::mm::Server *g_server = nullptr;
void handle_signal(int) { if (g_server) g_server->request_stop(); }
}

int main(int argc, char **argv)
{
    p5hrt::mm::ServerOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto next = [&]() -> const char * {
            if (i + 1 >= argc) { std::cerr << "p5hrtd-mm: " << arg << " necesita un valor\n"; std::exit(2); }
            return argv[++i];
        };
        if (arg == "-h" || arg == "--help") {
            std::cout << "p5hrtd-mm - daemon multimodelo de MVP 3\n\n"
                         "  --models DIR    Directorio de manifiestos (models).\n"
                         "  --socket RUTA   Socket de control.\n"
                         "  --affinity CPU  Fija el hilo de despacho.\n"
                         "  --max-in-flight N  Tope global de trabajos en vuelo (8).\n"
                         "  --mode OCTAL    Permisos del socket (0660).\n";
            return 0;
        } else if (arg == "--models") { options.models_dir = next(); }
        else if (arg == "--socket") { options.socket_path = next(); }
        else if (arg == "--affinity") { options.dispatch_affinity_cpu = std::atoi(next()); }
        else if (arg == "--max-in-flight") { options.max_total_in_flight = static_cast<uint32_t>(std::atoi(next())); }
        else if (arg == "--mode") { options.socket_mode = static_cast<unsigned>(std::strtoul(next(), nullptr, 8)); }
        else { std::cerr << "p5hrtd-mm: argumento desconocido '" << arg << "'\n"; return 2; }
    }

    p5hrt::mm::Server server(std::move(options));
    g_server = &server;
    struct sigaction action{};
    action.sa_handler = handle_signal;
    ::sigemptyset(&action.sa_mask);
    ::sigaction(SIGINT, &action, nullptr);
    ::sigaction(SIGTERM, &action, nullptr);
    ::signal(SIGPIPE, SIG_IGN);

    std::string error;
    const bool ok = server.run(error);
    g_server = nullptr;
    if (!ok) { std::cerr << "p5hrtd-mm: " << error << "\n"; return 1; }
    return 0;
}
