// p5hrt-warden: motor de respuesta en bucle cerrado (ADVISOR por defecto).
//
// Cierra el lazo de cron-watch: lee las periodicidades detectadas
// (/var/lib/p5hrt/cron-detect.txt), ATRIBUYE las ACCIONABLES a un proceso -un
// muestreador por-PID de CPU (utime+stime de /proc/<pid>/stat) a 10 Hz sobre la
// misma ventana de 51.2 s, + Goertzel a la frecuencia detectada; el culpable es el
// argmax, con puertas de confianza y margen- y, SOLO con --apply, lo AISLA con un
// CPUQuota de cgroup v2 (reversible via systemctl set-property --runtime).
//
// Por defecto es DRY-RUN: solo logea la accion que tomaria. Corre como root (para
// escribir cgroup) y SIN NPU (no es cliente del daemon). Salvaguardas: allowlist
// del stack, suelo de quota, auto-release cuando la periodicidad desaparece, TTL
// duro, rate-limit y auditoria. Honesto por diseno: solo cpu_user/cpu_system son
// atribuibles por-PID de forma fiable; el resto de features se logean como
// "no accionable" (las medias/gauges agregadas no mapean a un PID).

#include "p5hrt/clock.hpp"
#include "p5hrt/sysread.hpp"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace p5hrt;

namespace {

constexpr double kSampleHz = 10.0;
constexpr uint32_t kWindow = 512;       // 51.2 s, la ventana de cron-watch
constexpr uint32_t kRefreshSamples = 30; // rescan de candidatos cada 3 s
constexpr uint32_t kMaxCandidates = 40;  // top-N por CPU (acota el coste)

// Solo estas features son ACCIONABLES: derivan de utime/stime por-PID. El resto
// (cpu_busy/load1/proc_count/procs_running/mem/net/tcp/thermal) son agregados o
// gauges suavizados que NO mapean a un proceso -> advisory, nunca actuar.
const std::set<std::string> kActionable = {"cpu_user", "cpu_system"};

std::sig_atomic_t volatile g_stop = 0;
void on_signal(int) { g_stop = 1; }

struct Config {
    bool apply = false;         // false = DRY-RUN (advisor)
    bool auto_verify = false;   // --auto: actuar y VERIFICAR (revertir si el throttle no reduce la periodicidad -> atribucion erronea)
    int verify_cycles = 3;      // --auto: ciclos para confirmar que el throttle funciono
    int cooldown_s = 120;       // --auto: no re-throttlear una unidad revertida/soltada antes de esto
    std::string detect = "/var/lib/p5hrt/cron-detect.txt";
    std::string audit = "/var/lib/p5hrt/warden-audit.log";
    std::string state = "/var/lib/p5hrt/warden-state.txt";
    int poll_s = 5;             // cadencia de evaluacion
    double quota_pct = 40.0;    // CPUQuota a imponer (clamp de la rafaga)
    double confidence_min = 0.35; // pid_power / aggregate_power a la hz
    double margin_min = 2.0;    // top1 / top2
    double strength_min = 20.0; // fuerza minima de la deteccion (pico/mediana)
    int release_cycles = 2;     // ciclos sin la periodicidad -> soltar
    int max_hold_s = 900;       // TTL duro de un throttle
    int rate_per_min = 6;       // tope de acciones/min
    std::set<std::string> allow = {"p5hrtd.service", "homepulse.service", "p5hrt-cron.service",
                                   "p5hrt-web.service", "p5hrt-warden.service", "sshd.service",
                                   "dbus.service", "systemd-journald.service"};
    std::set<std::string> allow_comm = {"systemd", "sshd", "dbus-daemon", "p5hrtd", "homepulse",
                                        "cron-watch", "p5hrt-web", "p5hrt-warden", "init"};
};

struct Detection {
    std::string feature;
    double period_s = 0, hz = 0, strength = 0;
    int bin = 0;
};

// Lectura ROBUSTA de cron-detect.txt: cron-watch reescribe con fopen('w') sin
// rename atomico, asi que se valida que la cabecera declara hits=N y que hay N
// lineas; si no cuadra, es una lectura a medias y se descarta este ciclo.
bool read_detections(const std::string &path, uint64_t &uptime, std::vector<Detection> &out)
{
    std::ifstream f(path);
    if (!f) {
        return false;
    }
    std::string line;
    int declared = -1;
    out.clear();
    uptime = 0;
    while (std::getline(f, line)) {
        if (line.rfind("uptime_s=", 0) == 0) {
            std::sscanf(line.c_str(), "uptime_s=%llu", reinterpret_cast<unsigned long long *>(&uptime));
            const char *h = std::strstr(line.c_str(), "hits=");
            if (h) {
                declared = std::atoi(h + 5);
            }
        } else if (line.rfind("feature=", 0) == 0) {
            Detection d;
            char name[64] = {0};
            if (std::sscanf(line.c_str(), "feature=%63s period_s=%lf hz=%lf bin=%d strength=%lf",
                            name, &d.period_s, &d.hz, &d.bin, &d.strength) == 5) {
                d.feature = name;
                out.push_back(d);
            }
        }
    }
    return declared >= 0 && static_cast<int>(out.size()) == declared; // cuadra => no torn
}

// --- muestreador por-PID de CPU (utime+stime) ---
struct Series {
    std::string comm;
    std::vector<double> ring; // delta de jiffies por muestra
    uint32_t head = 0, count = 0;
    uint64_t last_cpu = 0;
    bool have_last = false;
    void push(double v)
    {
        if (ring.size() < kWindow) {
            ring.resize(kWindow, 0.0);
        }
        ring[head] = v;
        head = (head + 1) % kWindow;
        if (count < kWindow) {
            ++count;
        }
    }
};

bool read_pid_cpu(int pid, uint64_t &cpu, std::string &comm)
{
    char p[64];
    std::snprintf(p, sizeof(p), "/proc/%d/stat", pid);
    std::ifstream f(p);
    if (!f) {
        return false;
    }
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const char *open = std::strchr(s.c_str(), '(');
    const char *close = std::strrchr(s.c_str(), ')');
    if (!open || !close || close < open) {
        return false;
    }
    comm.assign(open + 1, static_cast<size_t>(close - open - 1));
    unsigned long ut = 0, st = 0;
    if (std::sscanf(close + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &st) != 2) {
        return false;
    }
    cpu = ut + st;
    return true;
}

// CPU agregada no-idle de /proc/stat (referencia para la confianza).
uint64_t read_agg_cpu()
{
    std::ifstream f("/proc/stat");
    std::string tag;
    unsigned long long u = 0, n = 0, s = 0, idle = 0, io = 0, irq = 0, sirq = 0, steal = 0;
    f >> tag >> u >> n >> s >> idle >> io >> irq >> sirq >> steal;
    return u + n + s + irq + sirq + steal; // no-idle, no-iowait
}

// Potencia de Goertzel a frecuencia hz sobre las ultimas N muestras del anillo.
double goertzel(const Series &sr, double hz)
{
    if (sr.count < kWindow / 2) {
        return 0.0;
    }
    const uint32_t N = sr.count;
    const double w = 2.0 * 3.14159265358979323846 * hz / kSampleHz;
    const double coeff = 2.0 * std::cos(w);
    double s0 = 0, s1 = 0, s2 = 0, mean = 0;
    // media (quitar DC para no medir el nivel, sino la oscilacion)
    for (uint32_t i = 0; i < N; ++i) {
        mean += sr.ring[(sr.head + kWindow - N + i) % kWindow];
    }
    mean /= N;
    for (uint32_t i = 0; i < N; ++i) {
        const double x = sr.ring[(sr.head + kWindow - N + i) % kWindow] - mean;
        s0 = x + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return s1 * s1 + s2 * s2 - coeff * s1 * s2; // |X_hz|^2
}

// Media de CPU de las ultimas n muestras del anillo (rate reciente), para medir si
// un throttle redujo DE VERDAD la CPU del ofensor -el efecto directo de un CPUQuota,
// que la fuerza normalizada de cron-watch no refleja-.
double series_recent_mean(const Series &sr, uint32_t n)
{
    if (sr.count == 0) {
        return 0.0;
    }
    const uint32_t take = std::min(n, sr.count);
    double sum = 0.0;
    for (uint32_t i = 0; i < take; ++i) {
        sum += sr.ring[(sr.head + kWindow - 1 - i) % kWindow];
    }
    return sum / take;
}

std::string resolve_unit(int pid)
{
    char p[64];
    std::snprintf(p, sizeof(p), "/proc/%d/cgroup", pid);
    std::ifstream f(p);
    std::string line;
    if (!std::getline(f, line)) {
        return "";
    }
    // formato v2: "0::/system.slice/foo.service" o ".../session-1.scope"
    const auto colons = line.rfind("::");
    if (colons == std::string::npos) {
        return "";
    }
    std::string path = line.substr(colons + 2);
    const auto slash = path.rfind('/');
    std::string leaf = slash == std::string::npos ? path : path.substr(slash + 1);
    const bool named = leaf.size() > 8 && (leaf.rfind(".service") == leaf.size() - 8 ||
                                           leaf.rfind(".scope") == leaf.size() - 6);
    if (!named) {
        return ""; // no es una unidad nombrable dedicada
    }
    // Charset estricto de nombre de unidad systemd: rechazar cualquier byte raro
    // (defensa en profundidad, aunque el actuador ya no use shell).
    for (char c : leaf) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_' ||
              c == '@' || c == ':' || c == '\\')) {
            return "";
        }
    }
    return leaf;
}

struct Throttle {
    std::string unit;
    std::string feature;
    double hz = 0;
    uint64_t applied_ns = 0;
    int missing = 0;              // ciclos consecutivos sin la periodicidad
    bool verified = false;        // --auto: el throttle redujo la periodicidad que lo disparo
    int checks = 0;               // --auto: ciclos esperando la verificacion
    double trigger_strength = 0;  // --auto: fuerza de la deteccion al aplicar (para medir la caida)
    int culprit_pid = 0;          // --auto: PID del ofensor al aplicar
    double pre_cpu = 0;           // --auto: CPU reciente del ofensor al aplicar (para medir la caida real)
};

FILE *g_audit = nullptr;
void audit(const char *fmt, ...)
{
    char ts[32];
    std::time_t t = std::time(nullptr);
    std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", std::localtime(&t));
    va_list ap;
    va_start(ap, fmt);
    char msg[512];
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "[%s] %s\n", ts, msg);
    if (g_audit) {
        std::fprintf(g_audit, "[%s] %s\n", ts, msg);
        std::fflush(g_audit);
    }
}

bool run_systemctl(const std::string &unit, const std::string &quota)
{
    // NUNCA por shell: el nombre de unidad viene de /proc/<pid>/cgroup, que NO es
    // de confianza (un proceso puede crear un cgroup-hoja con metacaracteres). Se
    // ejecuta con execvp + argv, asi ningun shell interpreta los argumentos.
    // quota vacio => soltar (CPUQuota=). --runtime => no persiste (fail-open).
    const std::string prop = "CPUQuota=" + quota;
    const pid_t pid = ::fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        const int devnull = ::open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            ::dup2(devnull, 1);
            ::dup2(devnull, 2);
        }
        const char *argv[] = {"systemctl", "set-property", "--runtime", unit.c_str(),
                              prop.c_str(), nullptr};
        ::execvp("systemctl", const_cast<char *const *>(argv));
        ::_exit(127);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

} // namespace

int main(int argc, char **argv)
{
    Config cfg;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        auto next = [&]() { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--apply") {
            cfg.apply = true;
        } else if (a == "--auto") {
            cfg.apply = true; // --auto = actuar Y verificar (revertir lo que no funciona)
            cfg.auto_verify = true;
        } else if (a == "--verify-cycles") {
            cfg.verify_cycles = std::atoi(next());
        } else if (a == "--cooldown") {
            cfg.cooldown_s = std::atoi(next());
        } else if (a == "--dry-run") {
            cfg.apply = false;
            cfg.auto_verify = false;
        } else if (a == "--detect") {
            cfg.detect = next();
        } else if (a == "--quota") {
            cfg.quota_pct = std::atof(next());
        } else if (a == "--poll") {
            cfg.poll_s = std::atoi(next());
        } else if (a == "--confidence") {
            cfg.confidence_min = std::atof(next());
        } else if (a == "--strength") {
            cfg.strength_min = std::atof(next());
        } else if (a == "--allow") {
            cfg.allow.insert(next());
        } else if (a == "-h" || a == "--help") {
            std::printf("p5hrt-warden [--dry-run|--apply|--auto] [--detect F] [--quota PCT] [--poll S] "
                        "[--confidence C] [--strength S] [--allow UNIDAD]\n"
                        "             [--verify-cycles N] [--cooldown S]\n"
                        "  --dry-run (def): solo logea la accion que tomaria (advisor).\n"
                        "  --apply: actua a ciegas (cgroup CPUQuota).\n"
                        "  --auto:  actua Y VERIFICA -si el throttle no reduce la periodicidad en\n"
                        "           --verify-cycles, lo REVIERTE (atribucion erronea) con --cooldown.\n");
            return 0;
        }
    }

    // Suelo/techo de quota (salvaguarda documentada): recortar la rafaga, nunca
    // congelar el proceso ni pedir una cuota absurda.
    if (cfg.quota_pct < 20.0) {
        cfg.quota_pct = 20.0;
    }
    if (cfg.quota_pct > 100.0) {
        cfg.quota_pct = 100.0;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    g_audit = std::fopen(cfg.audit.c_str(), "ae");

    const char *mode = cfg.auto_verify ? "AUTO (verificado)" : cfg.apply ? "APPLY" : "DRY-RUN";
    audit("p5hrt-warden arranca  modo=%s  quota=%.0f%%  conf_min=%.2f  strength_min=%.0f  poll=%ds",
          mode, cfg.quota_pct, cfg.confidence_min, cfg.strength_min, cfg.poll_s);
    if (cfg.apply) {
        audit("AVISO: modo %s activo -> aislara procesos con cgroup. Allowlist protege el stack.%s",
              mode,
              cfg.auto_verify ? " Verifica cada accion y revierte la que no reduce la periodicidad."
                              : "");
    }

    std::unordered_map<int, Series> pids;
    Series agg;
    std::vector<int> candidates;
    std::map<std::string, Throttle> active;      // unidad -> throttle
    std::map<std::string, uint64_t> cooldown;    // --auto: unidad -> no re-throttlear antes de este ns
    uint32_t sample_i = 0;
    uint64_t last_poll_ns = 0;
    // rate-limit: token bucket simple
    int tokens = cfg.rate_per_min;
    uint64_t token_refill_ns = monotonic_ns();

    while (!g_stop) {
        timespec pause{0, 100000000}; // 100 ms -> 10 Hz
        nanosleep(&pause, nullptr);

        // --- rescan de candidatos (top-N por CPU) cada kRefreshSamples ---
        if (sample_i % kRefreshSamples == 0) {
            std::vector<std::pair<uint64_t, int>> by_cpu;
            for (const auto &e : fs::directory_iterator("/proc")) {
                if (!e.is_directory()) {
                    continue;
                }
                const std::string name = e.path().filename().string();
                if (name.empty() || !std::isdigit(static_cast<unsigned char>(name[0]))) {
                    continue;
                }
                int pid = std::atoi(name.c_str());
                uint64_t cpu;
                std::string comm;
                if (read_pid_cpu(pid, cpu, comm)) {
                    auto &sr = pids[pid];
                    const uint64_t delta = sr.have_last && cpu >= sr.last_cpu ? cpu - sr.last_cpu : 0;
                    by_cpu.emplace_back(delta, pid);
                }
            }
            std::sort(by_cpu.rbegin(), by_cpu.rend());
            std::set<int> keep;
            candidates.clear();
            for (size_t k = 0; k < by_cpu.size() && k < kMaxCandidates; ++k) {
                keep.insert(by_cpu[k].second);
                candidates.push_back(by_cpu[k].second);
            }
            for (auto it = pids.begin(); it != pids.end();) {
                it = keep.count(it->first) ? std::next(it) : pids.erase(it);
            }
        }

        // --- muestrear CPU por-PID candidato + agregada ---
        for (int pid : candidates) {
            uint64_t cpu;
            std::string comm;
            if (!read_pid_cpu(pid, cpu, comm)) {
                continue;
            }
            auto &sr = pids[pid];
            // PID reusado (el contador retrocede) o identidad cambiada (otro comm):
            // descartar la serie vieja para no atribuir la oscilacion del proceso
            // muerto a uno nuevo (que podria estar en la allowlist).
            if (sr.have_last && (cpu < sr.last_cpu || (!sr.comm.empty() && sr.comm != comm))) {
                sr.ring.assign(kWindow, 0.0);
                sr.count = 0;
                sr.head = 0;
                sr.have_last = false;
            }
            sr.comm = comm;
            if (sr.have_last) {
                sr.push(static_cast<double>(cpu - sr.last_cpu));
            }
            sr.last_cpu = cpu;
            sr.have_last = true;
        }
        {
            uint64_t a = read_agg_cpu();
            if (agg.have_last) {
                agg.push(a >= agg.last_cpu ? static_cast<double>(a - agg.last_cpu) : 0.0);
            }
            agg.last_cpu = a;
            agg.have_last = true;
        }
        ++sample_i;

        // --- evaluacion cada poll_s ---
        const uint64_t now = monotonic_ns();
        if (now - last_poll_ns < static_cast<uint64_t>(cfg.poll_s) * 1000000000ULL) {
            continue;
        }
        last_poll_ns = now;
        // refill de tokens (1/min * poll)
        if (now - token_refill_ns >= 60000000000ULL) {
            tokens = cfg.rate_per_min;
            token_refill_ns = now;
        }

        uint64_t uptime = 0;
        std::vector<Detection> dets;
        // Aunque la lectura falle (fichero ausente o torn read), NO saltar el
        // ciclo: el auto-release/TTL de abajo debe correr igual (con live vacio ->
        // los throttles activos incrementan missing y el TTL duro se evalua). Si
        // no, un cron-detect.txt ausente dejaria throttles colgados para siempre.
        const bool detect_ok = read_detections(cfg.detect, uptime, dets);

        std::set<std::pair<std::string, int>> live; // (feature, bin) presentes ahora
        std::map<std::pair<std::string, int>, double> live_strength; // (feature,bin) -> fuerza actual
        for (size_t di = 0; detect_ok && di < dets.size(); ++di) {
            const Detection &d = dets[di];
            const int lbin = static_cast<int>(d.hz * kWindow / kSampleHz + 0.5);
            live.insert({d.feature, lbin});
            live_strength[{d.feature, lbin}] = d.strength;
            if (d.strength < cfg.strength_min) {
                continue;
            }
            if (!kActionable.count(d.feature)) {
                continue; // advisory: no accionable (no atribuible por-PID)
            }
            // atribuir: Goertzel a d.hz sobre cada candidato
            const double agg_p = goertzel(agg, d.hz);
            int top1 = -1;
            double p1 = 0, p2 = 0;
            for (int pid : candidates) {
                auto it = pids.find(pid);
                if (it == pids.end()) {
                    continue;
                }
                const double p = goertzel(it->second, d.hz);
                if (p > p1) {
                    p2 = p1;
                    p1 = p;
                    top1 = pid;
                } else if (p > p2) {
                    p2 = p;
                }
            }
            if (top1 < 0 || agg_p <= 0) {
                continue;
            }
            const double confidence = p1 / agg_p;
            const double margin = p2 > 0 ? p1 / p2 : 1e9;
            const std::string comm = pids[top1].comm;
            const std::string unit = resolve_unit(top1);
            const bool ok = confidence >= cfg.confidence_min && margin >= cfg.margin_min;
            if (!ok) {
                audit("adv: %s@%.4fHz(p%.0f) culpable ambiguo (pid %d '%s' conf=%.2f margin=%.1f) -> no accionable",
                      d.feature.c_str(), d.hz, d.strength, top1, comm.c_str(), confidence, margin);
                continue;
            }
            // allowlist: nunca tocar el stack ni procesos criticos
            if (top1 == 1 || cfg.allow_comm.count(comm) || (!unit.empty() && cfg.allow.count(unit))) {
                audit("adv: %s@%.4fHz -> culpable PROTEGIDO pid %d '%s' unit=%s (conf=%.2f) -> skip",
                      d.feature.c_str(), d.hz, top1, comm.c_str(), unit.empty() ? "-" : unit.c_str(),
                      confidence);
                continue;
            }
            if (unit.empty()) {
                audit("adv: %s@%.4fHz -> pid %d '%s' sin unidad nombrable (conf=%.2f) -> no accionable",
                      d.feature.c_str(), d.hz, top1, comm.c_str(), confidence);
                continue;
            }
            if (active.count(unit)) {
                active[unit].missing = 0; // ya throttleado; refrescar
                continue;
            }
            if (cfg.auto_verify) {
                auto cd = cooldown.find(unit);
                if (cd != cooldown.end() && now < cd->second) {
                    audit("cooldown: %s en enfriamiento (%.0fs restantes), se omite", unit.c_str(),
                          static_cast<double>(cd->second - now) / 1e9);
                    continue;
                }
            }
            // decidir accion
            if (!cfg.apply) {
                audit("DRY-RUN: aislaria unit=%s (pid %d '%s') a CPUQuota=%.0f%% por %s@%.4fHz "
                      "(periodo %.1fs, conf=%.2f, margin=%.1f, strength=%.0f)",
                      unit.c_str(), top1, comm.c_str(), cfg.quota_pct, d.feature.c_str(), d.hz,
                      d.period_s, confidence, margin, d.strength);
                continue;
            }
            if (tokens <= 0) {
                audit("rate-limit: se omite accion sobre %s (sin tokens este minuto)", unit.c_str());
                continue;
            }
            char q[16];
            std::snprintf(q, sizeof(q), "%.0f%%", cfg.quota_pct);
            if (run_systemctl(unit, q)) {
                --tokens;
                active[unit] = {unit, d.feature, d.hz, now, 0};
                active[unit].trigger_strength = d.strength;
                active[unit].culprit_pid = top1;
                active[unit].pre_cpu = series_recent_mean(pids[top1], 100);
                audit("%s: aislado unit=%s (pid %d '%s') CPUQuota=%s por %s@%.4fHz conf=%.2f strength=%.0f%s",
                      cfg.auto_verify ? "AUTO" : "APPLY", unit.c_str(), top1, comm.c_str(), q,
                      d.feature.c_str(), d.hz, confidence, d.strength,
                      cfg.auto_verify ? " (verificando...)" : "");
            } else {
                audit("ERROR: fallo set-property sobre %s", unit.c_str());
            }
        }

        // --- release/verificacion (lazo cerrado). AUTO: confirmar que el throttle
        //     redujo la periodicidad o REVERTIR (atribucion erronea); APPLY ciego:
        //     soltar por desaparicion o TTL. ---
        for (auto it = active.begin(); it != active.end();) {
            Throttle &t = it->second;
            const int bin = static_cast<int>(t.hz * kWindow / kSampleHz + 0.5);
            const bool still = live.count({t.feature, bin}) > 0;
            const bool ttl = now - t.applied_ns >= static_cast<uint64_t>(cfg.max_hold_s) * 1000000000ULL;

            // AUTO, aun sin verificar: si la periodicidad desaparecio -> VERIFICADO
            // (accion justificada). Si sigue tras verify_cycles -> el throttle no
            // funciono (atribucion erronea) -> REVERTIR y poner en cooldown.
            if (cfg.auto_verify && !t.verified && !ttl) {
                ++t.checks;
                // Exito = la periodicidad desaparecio O su fuerza cayo >=50% (el
                // throttle redujo la rafaga ofensora, aunque el periodo persista).
                const double cur_strength =
                    live_strength.count({t.feature, bin}) ? live_strength[{t.feature, bin}] : 0.0;
                // Caida de la CPU del ofensor: el efecto REAL de un CPUQuota (la
                // fuerza normalizada de cron-watch no lo refleja; la CPU cruda si).
                const double cur_cpu =
                    pids.count(t.culprit_pid) ? series_recent_mean(pids[t.culprit_pid], 100) : 0.0;
                const bool cpu_dropped = t.pre_cpu > 0 && cur_cpu <= t.pre_cpu * 0.6;
                const bool reduced = !still ||
                                     (t.trigger_strength > 0 && cur_strength <= t.trigger_strength * 0.5) ||
                                     cpu_dropped;
                if (reduced) {
                    t.verified = true;
                    audit("VERIFICADO: %s redujo %s@%.4fHz (fuerza %.0f->%.0f, cpu %.0f->%.0f) en %d ciclo(s) -> justificado",
                          t.unit.c_str(), t.feature.c_str(), t.hz, t.trigger_strength, cur_strength,
                          t.pre_cpu, cur_cpu, t.checks);
                    ++it;
                    continue;
                }
                if (t.checks >= cfg.verify_cycles) {
                    if (run_systemctl(t.unit, "")) {
                        audit("REVERT: %s NO redujo %s@%.4fHz tras %d ciclos (atribucion erronea) -> soltado + cooldown %ds",
                              t.unit.c_str(), t.feature.c_str(), t.hz, t.checks, cfg.cooldown_s);
                        cooldown[t.unit] = now + static_cast<uint64_t>(cfg.cooldown_s) * 1000000000ULL;
                        it = active.erase(it);
                    } else {
                        audit("ERROR: fallo al revertir %s; se reintentara", t.unit.c_str());
                        ++it;
                    }
                    continue;
                }
                ++it; // aun dentro de la ventana de verificacion
                continue;
            }

            // Un throttle VERIFICADO (AUTO) se mantiene hasta el TTL: su periodicidad
            // ausente es el throttle haciendo su trabajo, no motivo para soltar.
            if (!still) {
                ++t.missing;
            } else {
                t.missing = 0;
            }
            const bool do_release = cfg.auto_verify ? ttl : (t.missing >= cfg.release_cycles || ttl);
            if (do_release) {
                if (run_systemctl(t.unit, "")) {
                    audit("RELEASE: soltado unit=%s (%s) razon=%s", t.unit.c_str(), t.feature.c_str(),
                          ttl ? "TTL" : "periodicidad desaparecio");
                    if (cfg.auto_verify) {
                        cooldown[t.unit] = now + static_cast<uint64_t>(cfg.cooldown_s) * 1000000000ULL;
                    }
                    it = active.erase(it);
                } else {
                    audit("ERROR: fallo al soltar unit=%s; se reintentara", t.unit.c_str());
                    ++it;
                }
            } else {
                ++it;
            }
        }

        // --- estado observable para el panel/TUI ---
        if (FILE *sf = std::fopen(cfg.state.c_str(), "w")) {
            std::fprintf(sf, "# p5hrt-warden  modo=%s  activos=%zu  candidatos=%zu\n",
                         cfg.auto_verify ? "auto" : cfg.apply ? "apply" : "dry-run", active.size(),
                         candidates.size());
            for (const auto &e : active) {
                std::fprintf(sf, "unit=%s feature=%s hz=%.4f held_s=%.0f verified=%d\n",
                             e.first.c_str(), e.second.feature.c_str(), e.second.hz,
                             static_cast<double>(now - e.second.applied_ns) / 1e9,
                             e.second.verified ? 1 : 0);
            }
            std::fclose(sf);
        }
    }

    // Al salir: soltar TODOS los throttles (fail-open explicito, ademas de --runtime).
    for (auto &e : active) {
        bool released = false;
        for (int a = 0; a < 3 && !released; ++a) {
            released = run_systemctl(e.first, "");
        }
        audit("RELEASE (shutdown): unit=%s -> %s", e.first.c_str(),
              released ? "soltado" : "FALLO (revisar manualmente)");
    }
    audit("p5hrt-warden termina");
    if (g_audit) {
        std::fclose(g_audit);
    }
    return 0;
}
