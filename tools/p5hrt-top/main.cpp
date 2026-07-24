// p5hrt-top: monitor de terminal del runtime, estilo `top`.
//
// Observador de solo lectura, fuera del camino crítico: consulta el plano de
// control del daemon (métricas y trazas, a 4 Hz por defecto), lee el registro de
// eventos de HomePulse y la temperatura del SoC, y lo pinta con secuencias ANSI
// puras sobre un buffer reusado -sin ncurses, sin asignación por trama-.
//
// Tolera que el daemon o el registro no estén: los reintenta cada ciclo sin
// morir. `q` o Ctrl-C salen restaurando la terminal.

#include "p5hrt/client.hpp"
#include "p5hrt/clock.hpp"
#include "p5hrt/persist/event_log.hpp"

#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cinttypes>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using p5hrt::Client;
namespace persist = p5hrt::persist;

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true, std::memory_order_release); }

// Estados del modelo de telemetría; deben coincidir con telemetry_model.hpp.
constexpr std::array<std::string_view, 8> kStateNames = {
    "reposo",        "compilacion", "descarga",        "actualizacion",
    "transferencia", "escaneo",     "carga_intensiva", "desconocido",
};
// Color ANSI por estado (fondo calmado -> alerta).
constexpr std::array<const char *, 8> kStateColor = {
    "\033[32m", "\033[33m", "\033[36m", "\033[34m",
    "\033[35m", "\033[91m", "\033[31m", "\033[90m",
};

const char *kReset = "\033[0m";
const char *kBold = "\033[1m";
const char *kDim = "\033[2m";

// Terminal: se guarda el estado y se restaura al salir.
struct termios g_orig_termios;
bool g_termios_saved = false;

void restore_terminal()
{
    if (g_termios_saved) {
        ::tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_termios);
    }
    // Mostrar cursor, colores por defecto, y bajar una línea.
    const char *tail = "\033[?25h\033[0m\n";
    [[maybe_unused]] ssize_t n = ::write(STDOUT_FILENO, tail, std::strlen(tail));
}

void setup_terminal()
{
    if (::tcgetattr(STDIN_FILENO, &g_orig_termios) == 0) {
        g_termios_saved = true;
        struct termios raw = g_orig_termios;
        raw.c_lflag &= ~(static_cast<tcflag_t>(ICANON | ECHO)); // sin línea, sin eco
        ::tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    }
    const char *head = "\033[?25l\033[2J"; // ocultar cursor, limpiar
    [[maybe_unused]] ssize_t n = ::write(STDOUT_FILENO, head, std::strlen(head));
}

double read_temp_c()
{
    std::FILE *f = std::fopen("/sys/class/thermal/thermal_zone0/temp", "re");
    if (f == nullptr) {
        return 0.0;
    }
    long milli = 0;
    if (std::fscanf(f, "%ld", &milli) != 1) {
        milli = 0;
    }
    std::fclose(f);
    return static_cast<double>(milli) / 1000.0;
}

// Umbral de color: verde / amarillo / rojo según dos cortes.
const char *heat(double value, double warn, double bad)
{
    if (value >= bad) {
        return "\033[31m";
    }
    if (value >= warn) {
        return "\033[33m";
    }
    return "\033[32m";
}

// Barra [####----] de `width` con color por umbral.
void append_bar(std::string &out, double frac, int width, const char *color)
{
    if (frac < 0.0) {
        frac = 0.0;
    }
    if (frac > 1.0) {
        frac = 1.0;
    }
    const int filled = static_cast<int>(frac * width + 0.5);
    out += color;
    out += '[';
    for (int i = 0; i < width; ++i) {
        out += (i < filled) ? '#' : '-';
    }
    out += ']';
    out += kReset;
}

void append_line(std::string &out, const std::string &line)
{
    out += line;
    out += "\033[K\n"; // borrar hasta fin de línea, evitar restos del frame anterior
}

char buf[256];
std::string fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return std::string(buf);
}

struct Options {
    std::string socket_path = "/run/p5hrt/p5hrtd.sock";
    std::string log_path = "/var/lib/p5hrt/homepulse.eventlog";
    int interval_ms = 250;
};

void render(std::string &frame, const Options &opt, bool connected,
            const std::optional<Client::Metrics> &m, uint64_t now_wall_ns, persist::EventLog *log,
            const persist::EventRecord *events, size_t event_count, double temp)
{
    frame.clear();
    frame += "\033[H"; // al inicio, sin limpiar toda la pantalla (evita parpadeo)

    // Cabecera.
    std::time_t secs = static_cast<std::time_t>(now_wall_ns / 1000000000ULL);
    std::tm tm{};
    ::localtime_r(&secs, &tm);
    char clock[32];
    std::strftime(clock, sizeof(clock), "%Y-%m-%d %H:%M:%S", &tm);
    append_line(frame, fmt("%s%s p5hrt-top %s                                  %s",
                           kBold, "\033[36m", kReset, clock));

    if (!connected || !m) {
        append_line(frame, fmt("daemon %s  %s[desconectado]%s", opt.socket_path.c_str(),
                               "\033[31m", kReset));
        append_line(frame, "");
        append_line(frame, fmt("%s(esperando al daemon; se reintenta cada %d ms)%s", kDim,
                               opt.interval_ms, kReset));
    } else {
        const double up_s = static_cast<double>(m->uptime_ns) / 1e9;
        const int uh = static_cast<int>(up_s) / 3600;
        const int um = (static_cast<int>(up_s) % 3600) / 60;
        const int us_ = static_cast<int>(up_s) % 60;
        append_line(frame, fmt("daemon %s  %s[conectado]%s   uptime %dh%02dm%02ds",
                               opt.socket_path.c_str(), "\033[32m", kReset, uh, um, us_));
        append_line(frame, "");

        const double fps = up_s > 0 ? static_cast<double>(m->frames_completed) / up_s : 0.0;
        double occ = up_s > 0 ? (static_cast<double>(m->busy_ns) / 1e9) / up_s : 0.0;
        if (occ > 1.0) {
            occ = 1.0; // dispositivo serie: no puede pasar de 100%
        }
        std::string occ_bar;
        append_bar(occ_bar, occ, 20, heat(occ, 0.75, 0.95));
        append_line(frame, fmt("throughput   %s%7.0f fps%s      NPU  %s %3.0f%%", kBold, fps,
                               kReset, occ_bar.c_str(), occ * 100.0));

        auto us = [](uint64_t ns) { return static_cast<double>(ns) / 1000.0; };
        append_line(frame, fmt("latencia     total p50 %.0f  p90 %.0f  %sp99 %.0f%s  max %.0f us",
                               us(m->total_p50_ns), us(m->total_p90_ns),
                               heat(us(m->total_p99_ns), 1500, 4000), us(m->total_p99_ns), kReset,
                               us(m->total_max_ns)));
        append_line(frame, fmt("             NPU   p50 %.0f  p99 %.0f us", us(m->inference_p50_ns),
                               us(m->inference_p99_ns)));
        append_line(frame, fmt("en vuelo %u   cola %u   clientes %u   sesiones %u", m->in_flight_now,
                               m->submit_queue_depth, m->clients_connected, m->sessions_open));
        const char *ov = (m->submit_overflow || m->complete_overflow) ? "\033[31m" : "";
        append_line(frame, fmt("tramas       enviadas %" PRIu64 "  completadas %" PRIu64
                               "  fallidas %s%" PRIu64 "%s   overflow %s%" PRIu64 "/%" PRIu64 "%s",
                               m->frames_submitted, m->frames_completed,
                               m->frames_failed ? "\033[31m" : "", m->frames_failed, kReset, ov,
                               m->submit_overflow, m->complete_overflow, kReset));
        append_line(frame, fmt("daemon       RSS %" PRIu64 " kB    temp %s%.1f C%s", m->rss_kb,
                               heat(temp, 70, 80), temp, kReset));
    }

    append_line(frame, "");

    // HomePulse: estado actual + línea temporal desde el registro de eventos.
    if (log == nullptr) {
        append_line(frame, fmt("HomePulse    %s(sin registro: %s)%s", kDim, opt.log_path.c_str(),
                               kReset));
    } else if (event_count == 0) {
        append_line(frame, fmt("HomePulse    %s(registro vacío, aún sin eventos)%s", kDim, kReset));
    } else {
        const persist::EventRecord &cur = events[event_count - 1];
        const char *scolor = cur.state < 8 ? kStateColor[cur.state] : kDim;
        const char *sname = cur.state < 8 ? kStateNames[cur.state].data() : "?";
        const bool low = (cur.flags & persist::kFlagLowConfidence) != 0;
        append_line(frame, fmt("HomePulse    estado: %s%s%-15s%s  confianza %.2f%s   (%" PRIu64
                               " eventos)",
                               kBold, scolor, sname, kReset, static_cast<double>(cur.confidence),
                               low ? " \033[33m(baja)\033[0m" : "", log->total_appended()));
        // Línea temporal: un bloque coloreado por evento (los más recientes a la derecha).
        std::string bar = "timeline     ";
        for (size_t i = 0; i < event_count; ++i) {
            const persist::EventRecord &e = events[i];
            const char *c = e.state < 8 ? kStateColor[e.state] : kDim;
            bar += c;
            bar += (e.flags & persist::kFlagCorrection)
                       ? '!'
                       : ((e.flags & persist::kFlagTransition) ? '|' : '#');
        }
        bar += kReset;
        append_line(frame, bar);
    }

    append_line(frame, "");
    append_line(frame, fmt("%sq: salir   refresco %d ms%s", kDim, opt.interval_ms, kReset));
    frame += "\033[J"; // limpiar cualquier línea sobrante de un frame más alto
}

} // namespace

int main(int argc, char **argv)
{
    Options opt;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        auto next = [&](const char *what) -> const char * {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "p5hrt-top: %s necesita un valor\n", what);
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "-h" || a == "--help") {
            std::printf("p5hrt-top - monitor de terminal del runtime P5HRT\n\n"
                        "  --socket RUTA      Socket del daemon (%s).\n"
                        "  --log RUTA         Registro de eventos de HomePulse (%s).\n"
                        "  --interval-ms N    Refresco en ms (%d).\n"
                        "  q                  Salir.\n",
                        opt.socket_path.c_str(), opt.log_path.c_str(), opt.interval_ms);
            return 0;
        } else if (a == "--socket") {
            opt.socket_path = next("--socket");
        } else if (a == "--log") {
            opt.log_path = next("--log");
        } else if (a == "--interval-ms") {
            opt.interval_ms = std::atoi(next("--interval-ms"));
            if (opt.interval_ms < 50) {
                opt.interval_ms = 50; // no martillear el mutex del despacho
            }
        } else {
            std::fprintf(stderr, "p5hrt-top: argumento desconocido '%.*s'\n",
                         static_cast<int>(a.size()), a.data());
            return 2;
        }
    }

    const bool stdin_tty = ::isatty(STDIN_FILENO) == 1;
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    setup_terminal();
    std::atexit(restore_terminal);

    Client client;
    bool connected = false;
    std::unique_ptr<persist::EventLog> log;
    std::string frame;
    frame.reserve(8192);
    // Buffer reusado para los eventos recientes: sin asignación por trama.
    std::vector<persist::EventRecord> events(48);

    while (!g_stop.load(std::memory_order_acquire)) {
        std::string error;

        // (Re)conectar al daemon si hace falta.
        if (!connected) {
            connected = client.connect(opt.socket_path, error);
        }
        std::optional<Client::Metrics> metrics;
        if (connected) {
            metrics = client.query_metrics(error);
            if (!metrics) {
                connected = false; // el daemon cayó o cerró: reintentar
            }
        }

        // (Re)abrir el registro de eventos si hace falta y leer los ~48 recientes
        // directamente en el buffer reusado (read_recent ya devuelve los últimos).
        if (!log) {
            log = persist::EventLog::open_readonly(opt.log_path, error);
        }
        size_t event_count = 0;
        if (log) {
            event_count = log->read_recent(events.data(), events.size());
        }

        render(frame, opt, connected, metrics, p5hrt::realtime_ns(), log.get(), events.data(),
               event_count, read_temp_c());
        [[maybe_unused]] ssize_t n = ::write(STDOUT_FILENO, frame.data(), frame.size());

        // Esperar hasta interval_ms marcando el ritmo de refresco. En una terminal
        // real, una tecla ('q'/ESC) sale de inmediato; si stdin no es una terminal
        // (tubería, systemd, captura), se duerme sin sondear -así no gira en vacío-.
        if (stdin_tty) {
            pollfd pfd{STDIN_FILENO, POLLIN, 0};
            if (::poll(&pfd, 1, opt.interval_ms) > 0 && (pfd.revents & POLLIN)) {
                char c = 0;
                if (::read(STDIN_FILENO, &c, 1) == 1 && (c == 'q' || c == 'Q' || c == 27)) {
                    break;
                }
            }
        } else {
            timespec ts{opt.interval_ms / 1000, (opt.interval_ms % 1000) * 1000000L};
            ::nanosleep(&ts, nullptr);
        }
    }

    restore_terminal();
    return 0;
}
