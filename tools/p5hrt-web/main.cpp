// p5hrt-web: dashboard web del runtime, fuera de banda.
//
// Servidor HTTP mínimo que sirve un panel HTML autocontenido (sin CDN ni libs
// externas) y una corriente de eventos SSE (`text/event-stream`): cada intervalo
// consulta el plano de control del daemon y el registro de HomePulse y empuja un
// JSON al navegador, que lo pinta con JS y un canvas. SSE en vez de WebSocket:
// el panel solo necesita empuje unidireccional, sin handshake ni framing.
//
// Es un observador de solo lectura, fuera del camino crítico de inferencia.

#include "p5hrt/client.hpp"
#include "p5hrt/clock.hpp"
#include "p5hrt/persist/event_log.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ctime>

#include <atomic>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace {

using p5hrt::Client;
namespace persist = p5hrt::persist;

std::atomic<bool> g_stop{false};
int g_listen_fd = -1;
void on_signal(int)
{
    g_stop.store(true, std::memory_order_release);
    if (g_listen_fd >= 0) {
        ::shutdown(g_listen_fd, SHUT_RDWR); // desbloquear accept
    }
}

struct Options {
    std::string bind_addr = "0.0.0.0"; // panel de LAN; --bind 127.0.0.1 para local
    uint16_t port = 8080;
    std::string socket_path = "/run/p5hrt/p5hrtd.sock";
    std::string log_path = "/var/lib/p5hrt/homepulse.eventlog";
    int interval_ms = 500;
};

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

// Salud del sistema (no del daemon): carga, memoria y CPU%. El observador lee
// /proc; está fuera del camino crítico. El CPU% necesita un delta entre ciclos,
// así que arrastra el estado previo de /proc/stat.
struct Sys {
    double load1 = 0, load5 = 0, load15 = 0;
    double mem_used = 0; // %
    double cpu = 0;      // % ocupada
};

void read_loadavg(Sys &s)
{
    std::FILE *f = std::fopen("/proc/loadavg", "re");
    if (f != nullptr) {
        if (std::fscanf(f, "%lf %lf %lf", &s.load1, &s.load5, &s.load15) != 3) {
            s.load1 = s.load5 = s.load15 = 0;
        }
        std::fclose(f);
    }
}

void read_mem(Sys &s)
{
    std::FILE *f = std::fopen("/proc/meminfo", "re");
    if (f == nullptr) {
        return;
    }
    char line[128];
    unsigned long total = 0, avail = 0;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        unsigned long v = 0;
        if (std::sscanf(line, "MemTotal: %lu kB", &v) == 1) {
            total = v;
        } else if (std::sscanf(line, "MemAvailable: %lu kB", &v) == 1) {
            avail = v;
        }
        if (total != 0 && avail != 0) {
            break;
        }
    }
    std::fclose(f);
    if (total != 0) {
        s.mem_used = 100.0 * (1.0 - static_cast<double>(avail) / static_cast<double>(total));
    }
}

void read_cpu(Sys &s, unsigned long long &prev_total, unsigned long long &prev_idle)
{
    std::FILE *f = std::fopen("/proc/stat", "re");
    if (f == nullptr) {
        return;
    }
    unsigned long long u = 0, n = 0, sy = 0, id = 0, io = 0, ir = 0, so = 0, st = 0;
    const int got = std::fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &u, &n, &sy, &id,
                                &io, &ir, &so, &st);
    std::fclose(f);
    if (got < 8) {
        return;
    }
    const unsigned long long idle = id + io;
    const unsigned long long total = u + n + sy + id + io + ir + so + st;
    if (prev_total != 0 && total > prev_total) {
        const unsigned long long dt = total - prev_total;
        const unsigned long long di = idle - prev_idle;
        s.cpu = 100.0 * static_cast<double>(dt - di) / static_cast<double>(dt);
    }
    prev_total = total;
    prev_idle = idle;
}

bool send_all(int fd, const char *data, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}
bool send_str(int fd, std::string_view s) { return send_all(fd, s.data(), s.size()); }

// Snapshot -> JSON. state/flags van como índices; el nombre y color viven en el JS.
// --- Señales del lazo cerrado: se leen de los ficheros que publican anomaly-watch,
// cron-watch y el warden, para surfacearlas en el panel. Ficheros diminutos: leerlos
// cada intervalo SSE es barato y no requiere fork ni systemctl. La antiguedad (age)
// del fichero delata si el servicio que lo escribe sigue vivo. ---
struct Signals {
    bool anom = false;
    char anom_state[24] = "?";
    double anom_mse = 0, anom_z = 0, anom_base = 0, anom_age = 1e9;
    char anom_worst[24] = "-";
    struct Cron {
        char feature[24] = "";
        double period_s = 0, hz = 0, strength = 0;
    };
    std::vector<Cron> cron;
    double cron_age = 1e9, warden_age = 1e9;
    char warden_mode[16] = "?";
    int warden_active = 0;
    struct Thr {
        char unit[72] = "", feature[24] = "";
        double held_s = 0;
    };
    std::vector<Thr> thr;
    bool has_switch = false;
    char sw_from[24] = "", sw_to[24] = "", sw_reason[24] = "";
    double sw_age = 1e9; // segundos desde el ultimo rollback (append-only -> persiste)
};

std::string slurp(const char *path)
{
    std::FILE *f = std::fopen(path, "re");
    if (f == nullptr) {
        return {};
    }
    std::string out;
    char buf[1024];
    size_t got = 0;
    while ((got = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, got);
    }
    std::fclose(f);
    return out;
}

double file_age_s(const char *path)
{
    struct stat st;
    if (::stat(path, &st) != 0) {
        return 1e9;
    }
    return static_cast<double>(std::time(nullptr) - st.st_mtime);
}

bool field_d(const std::string &t, const char *key, double &out)
{
    const char *p = std::strstr(t.c_str(), key);
    return p != nullptr && std::sscanf(p + std::strlen(key), "%lf", &out) == 1;
}
bool field_s(const std::string &t, const char *key, char *out, int n)
{
    const char *p = std::strstr(t.c_str(), key);
    char fmt[16];
    std::snprintf(fmt, sizeof(fmt), "%%%ds", n - 1);
    return p != nullptr && std::sscanf(p + std::strlen(key), fmt, out) == 1;
}

void read_signals(Signals &s)
{
    std::string t = slurp("/var/lib/p5hrt/anomaly.txt");
    if (field_s(t, "state=", s.anom_state, sizeof(s.anom_state))) {
        s.anom = true;
        field_d(t, "mse=", s.anom_mse);
        field_d(t, "z=", s.anom_z);
        field_d(t, "baseline=", s.anom_base);
        field_s(t, "worst=", s.anom_worst, sizeof(s.anom_worst));
        s.anom_age = file_age_s("/var/lib/p5hrt/anomaly.txt");
    }

    t = slurp("/var/lib/p5hrt/cron-detect.txt");
    if (!t.empty()) {
        s.cron_age = file_age_s("/var/lib/p5hrt/cron-detect.txt");
        size_t pos = 0;
        while ((pos = t.find("feature=", pos)) != std::string::npos && s.cron.size() < 8) {
            Signals::Cron c;
            int bin = 0;
            if (std::sscanf(t.c_str() + pos, "feature=%23s period_s=%lf hz=%lf bin=%d strength=%lf",
                            c.feature, &c.period_s, &c.hz, &bin, &c.strength) == 5) {
                s.cron.push_back(c);
            }
            pos += 8;
        }
    }

    t = slurp("/var/lib/p5hrt/warden-state.txt");
    if (!t.empty()) {
        s.warden_age = file_age_s("/var/lib/p5hrt/warden-state.txt");
        field_s(t, "modo=", s.warden_mode, sizeof(s.warden_mode));
        double a = 0;
        if (field_d(t, "activos=", a)) {
            s.warden_active = static_cast<int>(a);
        }
        size_t pos = 0;
        while ((pos = t.find("unit=", pos)) != std::string::npos && s.thr.size() < 8) {
            Signals::Thr th;
            if (std::sscanf(t.c_str() + pos, "unit=%71s feature=%23s hz=%*f held_s=%lf", th.unit,
                            th.feature, &th.held_s) == 3) {
                s.thr.push_back(th);
            }
            pos += 5;
        }
    }

    t = slurp("/var/lib/p5hrt/model-switch.txt");
    const size_t last = t.rfind("wall="); // cada registro empieza por wall=
    if (last != std::string::npos && t.find("from=", last) != std::string::npos) {
        const std::string tail = t.substr(last);
        s.has_switch = true;
        field_s(tail, "from=", s.sw_from, sizeof(s.sw_from));
        field_s(tail, "to=", s.sw_to, sizeof(s.sw_to));
        field_s(tail, "reason=", s.sw_reason, sizeof(s.sw_reason));
        double wall = 0;
        s.sw_age = field_d(tail, "wall=", wall) && wall > 0
                       ? static_cast<double>(std::time(nullptr)) - wall
                       : 1e9;
    }
}

std::string build_json(bool connected, const Client::Metrics *m, persist::EventLog *log,
                       const persist::EventRecord *events, size_t n, double temp, const Sys &sys,
                       const std::vector<Client::Trace> *traces, const Signals &sig)
{
    std::string j;
    j.reserve(2048);
    char b[512];
    auto add = [&](const char *fmt, auto... args) {
        std::snprintf(b, sizeof(b), fmt, args...);
        j += b;
    };

    j += "{";
    add("\"connected\":%d,", connected ? 1 : 0);
    if (connected && m != nullptr) {
        const double up = static_cast<double>(m->uptime_ns) / 1e9;
        const double fps = up > 0 ? static_cast<double>(m->frames_completed) / up : 0.0;
        double npu = up > 0 ? (static_cast<double>(m->busy_ns) / 1e9) / up : 0.0;
        if (npu > 1.0) {
            npu = 1.0;
        }
        add("\"uptime_s\":%.0f,\"fps\":%.0f,\"npu\":%.3f,\"rss_kb\":%llu,", up, fps, npu,
            static_cast<unsigned long long>(m->rss_kb));
        auto us = [](uint64_t ns) { return static_cast<double>(ns) / 1000.0; };
        add("\"lat\":{\"p50\":%.0f,\"p90\":%.0f,\"p99\":%.0f,\"max\":%.0f,\"npu_p50\":%.0f,\"npu_p99\":%.0f},",
            us(m->total_p50_ns), us(m->total_p90_ns), us(m->total_p99_ns), us(m->total_max_ns),
            us(m->inference_p50_ns), us(m->inference_p99_ns));
        add("\"cnt\":{\"clients\":%u,\"sessions\":%u,\"in_flight\":%u,\"queue\":%u,\"submitted\":%llu,"
            "\"completed\":%llu,\"failed\":%llu,\"overflow\":%llu},",
            m->clients_connected, m->sessions_open, m->in_flight_now, m->submit_queue_depth,
            static_cast<unsigned long long>(m->frames_submitted),
            static_cast<unsigned long long>(m->frames_completed),
            static_cast<unsigned long long>(m->frames_failed),
            static_cast<unsigned long long>(m->submit_overflow + m->complete_overflow));
    }
    add("\"temp\":%.1f,", temp);
    add("\"sys\":{\"load1\":%.2f,\"load5\":%.2f,\"load15\":%.2f,\"mem\":%.1f,\"cpu\":%.1f},",
        sys.load1, sys.load5, sys.load15, sys.mem_used, sys.cpu);

    // Trazas recientes: [queue_us, inference_us, total_us] por solicitud.
    j += "\"traces\":[";
    if (traces != nullptr) {
        auto us = [](uint64_t ns) { return static_cast<double>(ns) / 1000.0; };
        for (size_t i = 0; i < traces->size(); ++i) {
            const Client::Trace &t = (*traces)[i];
            add("%s[%.0f,%.0f,%.0f]", i ? "," : "", us(t.queue_ns), us(t.inference_ns),
                us(t.total_ns));
        }
    }
    j += "],";

    // HomePulse.
    if (log != nullptr && n > 0) {
        const persist::EventRecord &cur = events[n - 1];
        add("\"hp\":{\"state\":%u,\"conf\":%.2f,\"low\":%d,\"total\":%llu,\"tl\":[", cur.state,
            static_cast<double>(cur.confidence),
            (cur.flags & persist::kFlagLowConfidence) ? 1 : 0,
            static_cast<unsigned long long>(log->total_appended()));
        for (size_t i = 0; i < n; ++i) {
            add("%s[%u,%u]", i ? "," : "", events[i].state, events[i].flags);
        }
        j += "]}";
    } else {
        j += "\"hp\":null";
    }

    // --- Señales del lazo cerrado: anomalias, periodicidades, warden, rollback. ---
    j += ",\"anom\":";
    if (sig.anom) {
        add("{\"state\":\"%s\",\"mse\":%.1f,\"z\":%.1f,\"base\":%.1f,\"worst\":\"%s\",\"age\":%.0f}",
            sig.anom_state, sig.anom_mse, sig.anom_z, sig.anom_base, sig.anom_worst, sig.anom_age);
    } else {
        j += "null";
    }
    j += ",\"cron\":[";
    for (size_t i = 0; i < sig.cron.size(); ++i) {
        add("%s{\"f\":\"%s\",\"p\":%.1f,\"hz\":%.4f,\"s\":%.0f}", i ? "," : "", sig.cron[i].feature,
            sig.cron[i].period_s, sig.cron[i].hz, sig.cron[i].strength);
    }
    add("],\"cron_age\":%.0f", sig.cron_age);
    add(",\"warden\":{\"mode\":\"%s\",\"active\":%d,\"age\":%.0f,\"thr\":[", sig.warden_mode,
        sig.warden_active, sig.warden_age);
    for (size_t i = 0; i < sig.thr.size(); ++i) {
        add("%s{\"u\":\"%s\",\"f\":\"%s\",\"h\":%.0f}", i ? "," : "", sig.thr[i].unit,
            sig.thr[i].feature, sig.thr[i].held_s);
    }
    j += "]}";
    j += ",\"sw\":";
    if (sig.has_switch) {
        add("{\"from\":\"%s\",\"to\":\"%s\",\"reason\":\"%s\",\"age\":%.0f}", sig.sw_from, sig.sw_to,
            sig.sw_reason, sig.sw_age);
    } else {
        j += "null";
    }

    j += "}";
    return j;
}

const char *kHtml = R"HTML(<!doctype html><html lang="es"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>p5hrt-web</title><style>
:root{--bg:#0e1116;--card:#171b22;--fg:#e6edf3;--dim:#8b949e;--line:#30363d;
--g:#3fb950;--y:#d29922;--r:#f85149;--c:#39c5cf;--b:#58a6ff}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);
font:14px/1.4 ui-monospace,SFMono-Regular,Menlo,monospace;-webkit-font-smoothing:antialiased}
header{display:flex;justify-content:space-between;align-items:center;gap:12px;padding:12px 18px;border-bottom:1px solid var(--line);flex-wrap:wrap}
h1{font-size:16px;margin:0;letter-spacing:1px}
.opts{display:flex;gap:8px;align-items:center;font-size:12px}
.opts button,.opts select{background:#0d1117;color:var(--fg);border:1px solid var(--line);border-radius:5px;padding:4px 10px;font:inherit;font-size:12px;cursor:pointer}
.opts button.active{border-color:var(--c);color:var(--c)}
#status{font-size:12px;display:inline-flex;align-items:center;gap:6px}
#status::before{content:"";width:8px;height:8px;border-radius:50%;background:currentColor}
.on{color:var(--g)}.off{color:var(--r)}
.wrap{padding:16px;display:grid;gap:14px;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));max-width:1120px;margin:0 auto}
.card{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:12px 14px}
.card h2{margin:0 0 8px;font-size:11px;text-transform:uppercase;letter-spacing:1px;color:var(--dim);font-weight:600;display:flex;justify-content:space-between;align-items:center}
.big{font-size:28px;font-weight:700;font-variant-numeric:tabular-nums}.unit{font-size:13px;color:var(--dim);margin-left:4px}
.sub{font-size:12px;color:var(--dim);margin-top:4px;font-variant-numeric:tabular-nums}
.full{grid-column:1/-1}.half{grid-column:span 2}
.bar{height:9px;background:#0d1117;border-radius:5px;overflow:hidden;margin-top:6px}
.bar>i{display:block;height:100%;width:0;transition:width .4s ease,background .4s ease}
.rows>div{display:flex;justify-content:space-between;margin:6px 0 2px;font-size:12px}
canvas{width:100%;display:block}#chart{height:190px}#scatter{height:150px}
.tabs{display:flex;gap:4px}.tabs button{background:none;border:1px solid var(--line);color:var(--dim);border-radius:5px;padding:2px 8px;font:inherit;font-size:11px;cursor:pointer}
.tabs button.active{border-color:var(--c);color:var(--c)}
#tl{display:flex;gap:2px;flex-wrap:wrap;margin-top:8px}#tl>i{width:11px;height:18px;border-radius:2px}
#dist{display:flex;height:16px;border-radius:4px;overflow:hidden;margin-top:10px;background:#0d1117}#dist>i{height:100%}
.st{font-size:24px;font-weight:700}
.leg{display:flex;gap:12px;flex-wrap:wrap;font-size:11px;color:var(--dim);margin-top:10px}
.leg span{display:inline-flex;align-items:center;gap:5px;font-variant-numeric:tabular-nums}
.leg i{width:10px;height:10px;border-radius:2px;display:inline-block}.leg b{color:var(--fg)}
#alert{display:none;border-color:var(--r);background:#2b1416;color:#ffb4ae;font-size:13px;line-height:1.8;padding:10px 14px}
#alert.on{display:block}#alert div{display:flex;align-items:center;gap:8px}
h2 span{font-weight:400;text-transform:none;letter-spacing:0}
.rows .dim{color:var(--dim)}#cron b,#warden b{font-variant-numeric:tabular-nums}
</style></head><body>
<header><h1>P5HRT &mdash; panel</h1>
<div class="opts"><button id="pause">&#10073;&#10073; pausa</button>
<label>refresco <select id="rate"><option value="250">250ms</option><option value="500" selected>500ms</option><option value="1000">1s</option><option value="2000">2s</option></select></label>
<span id="status" class="off">desconectado</span></div></header>
<div class="wrap">
<div class="card full" id="alert">&nbsp;</div>
<div class="card"><h2>throughput</h2><div><span id="fps" class="big">&ndash;</span><span class="unit">fps</span></div></div>
<div class="card"><h2>ocupaci&oacute;n NPU</h2><div><span id="npu" class="big">&ndash;</span><span class="unit">%</span></div><div class="bar"><i id="npubar"></i></div></div>
<div class="card"><h2>temp SoC</h2><div><span id="temp" class="big">&ndash;</span><span class="unit">&deg;C</span></div></div>
<div class="card"><h2>RSS daemon</h2><div><span id="rss" class="big">&ndash;</span><span class="unit">MB</span></div></div>
<div class="card half"><h2>anomal&iacute;a &middot; autoencoder</h2><div><span id="anomState" class="st">&ndash;</span></div>
<div class="bar"><i id="anomBar"></i></div><div class="sub" id="anomSub"></div></div>
<div class="card half"><h2>salud del sistema</h2>
<div class="rows"><div><span>CPU</span><b id="cpu">&ndash;</b></div></div><div class="bar"><i id="cpubar"></i></div>
<div class="rows"><div><span>memoria</span><b id="mem">&ndash;</b></div></div><div class="bar"><i id="membar"></i></div>
<div class="sub" id="load">carga &ndash;</div></div>
<div class="card half"><h2>latencia por solicitud (&micro;s, recientes)</h2><canvas id="scatter"></canvas>
<div class="leg"><span><i style="background:var(--g)"></i>cola</span><span><i style="background:var(--b)"></i>inferencia (NPU)</span><span>punto = total</span></div></div>
<div class="card full"><h2><span id="chartTitle">latencia e2e (&micro;s)</span>
<span class="tabs"><button data-m="lat" class="active">latencia</button><button data-m="fps">throughput</button><button data-m="npu">NPU</button><button data-m="temp">temp</button></span></h2>
<canvas id="chart"></canvas>
<div class="leg" id="chartLeg"></div></div>
<div class="card full"><h2>contadores</h2><div class="sub" id="cnt">&ndash;</div></div>
<div class="card half"><h2>periodicidades &middot; FFT en NPU <span id="cronAge"></span></h2><div id="cron" class="rows">&ndash;</div></div>
<div class="card half"><h2>warden &middot; closed-loop <span id="wardenMode"></span></h2><div id="warden" class="rows">&ndash;</div></div>
<div class="card full"><h2>HomePulse</h2><div class="st" id="hpstate">&ndash;</div><div class="sub" id="hpconf"></div>
<div id="dist"></div><div id="tl"></div><div class="leg" id="hpleg"></div></div>
</div>
<script>
const NAMES=["reposo","compilacion","descarga","actualizacion","transferencia","escaneo","carga_intensiva","desconocido"];
const COL=["#3fb950","#d29922","#39c5cf","#58a6ff","#bc8cff","#ff7b72","#f85149","#6e7681"];
const MAX=120,hist={p50:[],p90:[],p99:[],fps:[],npu:[],temp:[]};let traces=[],metric="lat",paused=false,last=null;
const $=id=>document.getElementById(id);
function push(a,v){a.push(v);if(a.length>MAX)a.shift();}
function grid(x,w,h,mx,unit){x.strokeStyle="#232a33";x.lineWidth=1;x.fillStyle="#8b949e";x.font="10px ui-monospace,monospace";
for(let i=0;i<=4;i++){const yy=Math.round(h*i/4)+.5;x.beginPath();x.moveTo(28,yy);x.lineTo(w,yy);x.stroke();x.fillText(fmt(mx*(1-i/4))+unit,2,yy+11);}}
function fmt(v){return v>=1000?(v/1000).toFixed(1)+"k":Math.round(v);}
function ctx(id){const c=$(id),dpr=devicePixelRatio||1,w=c.clientWidth,h=c.clientHeight;c.width=w*dpr;c.height=h*dpr;const x=c.getContext("2d");x.scale(dpr,dpr);x.clearRect(0,0,w,h);return[x,w,h];}
function line(x,w,h,a,mx,col){if(a.length<2)return;const step=(w-28)/(MAX-1);
x.beginPath();a.forEach((v,i)=>{const px=28+(i+(MAX-a.length))*step,py=h-(v/mx)*h;i?x.lineTo(px,py):x.moveTo(px,py);});
x.lineTo(28+(MAX-1)*step,h);x.lineTo(28+(MAX-a.length)*step,h);x.closePath();const g=x.createLinearGradient(0,0,0,h);g.addColorStop(0,col+"22");g.addColorStop(1,col+"00");x.fillStyle=g;x.fill();
x.strokeStyle=col;x.lineWidth=1.6;x.beginPath();a.forEach((v,i)=>{const px=28+(i+(MAX-a.length))*step,py=h-(v/mx)*h;i?x.lineTo(px,py):x.moveTo(px,py);});x.stroke();
const lx=28+(MAX-1)*step,ly=h-(a[a.length-1]/mx)*h;x.fillStyle=col;x.beginPath();x.arc(lx,ly,2.5,0,7);x.fill();}
function drawChart(){const[x,w,h]=ctx("chart");let series,cols,unit="",title;
if(metric=="lat"){series=[hist.p50,hist.p90,hist.p99];cols=["#3fb950","#d29922","#f85149"];title="latencia e2e (&micro;s)";
$("chartLeg").innerHTML='<span><i style="background:var(--g)"></i>p50</span><span><i style="background:var(--y)"></i>p90</span><span><i style="background:var(--r)"></i>p99</span>';}
else if(metric=="fps"){series=[hist.fps];cols=["#39c5cf"];title="throughput (fps)";$("chartLeg").innerHTML="";}
else if(metric=="npu"){series=[hist.npu.map(v=>v*100)];cols=["#bc8cff"];unit="%";title="ocupaci&oacute;n NPU (%)";$("chartLeg").innerHTML="";}
else{series=[hist.temp];cols=["#ff7b72"];unit="&deg;";title="temperatura (&deg;C)";$("chartLeg").innerHTML="";}
$("chartTitle").innerHTML=title;let mx=1;for(const s of series)for(const v of s)if(v>mx)mx=v;mx*=1.15;
grid(x,w,h,mx,unit=="%"?"":"" );series.forEach((s,i)=>line(x,w,h,s,mx,cols[i]));}
function drawScatter(){const[x,w,h]=ctx("scatter");if(!traces.length){return;}let mx=1;for(const t of traces)if(t[2]>mx)mx=t[2];mx*=1.15;
grid(x,w,h,mx,"");const step=(w-28)/Math.max(traces.length-1,1);
traces.forEach((t,i)=>{const px=28+i*step;
// barra apilada cola+inferencia
const yq=h-(t[0]/mx)*h,yi=h-((t[0]+t[1])/mx)*h;x.strokeStyle="#3fb95088";x.beginPath();x.moveTo(px,h);x.lineTo(px,yq);x.stroke();
x.strokeStyle="#58a6ff88";x.beginPath();x.moveTo(px,yq);x.lineTo(px,yi);x.stroke();
const yt=h-(t[2]/mx)*h,c=t[2]>2000?"#f85149":t[2]>800?"#d29922":"#3fb950";x.fillStyle=c;x.beginPath();x.arc(px,yt,2,0,7);x.fill();});}
function render(d){
$("status").textContent=d.connected?"conectado":"daemon desconectado";$("status").className=d.connected?"on":"off";
$("temp").textContent=d.temp?d.temp.toFixed(1):"&ndash;";
if(d.sys){$("cpu").textContent=d.sys.cpu.toFixed(0)+"%";$("cpubar").style.width=d.sys.cpu+"%";$("cpubar").style.background=d.sys.cpu>85?"#f85149":d.sys.cpu>60?"#d29922":"#39c5cf";
$("mem").textContent=d.sys.mem.toFixed(0)+"%";$("membar").style.width=d.sys.mem+"%";$("membar").style.background=d.sys.mem>85?"#f85149":"#39c5cf";
$("load").textContent=`carga  ${d.sys.load1.toFixed(2)} / ${d.sys.load5.toFixed(2)} / ${d.sys.load15.toFixed(2)}  (1/5/15 min)`;}
if(d.connected){$("fps").textContent=Math.round(d.fps);const np=Math.round(d.npu*100);$("npu").textContent=np;
$("npubar").style.width=np+"%";$("npubar").style.background=np>95?"#f85149":np>75?"#d29922":"#39c5cf";
$("rss").textContent=(d.rss_kb/1024).toFixed(1);
const c=d.cnt;$("cnt").textContent=`clientes ${c.clients}  &middot;  sesiones ${c.sessions}  &middot;  en vuelo ${c.in_flight}  &middot;  cola ${c.queue}  &middot;  enviadas ${c.submitted}  &middot;  completadas ${c.completed}  &middot;  fallidas ${c.failed}  &middot;  overflow ${c.overflow}`;
push(hist.p50,d.lat.p50);push(hist.p90,d.lat.p90);push(hist.p99,d.lat.p99);push(hist.fps,d.fps);push(hist.npu,d.npu);push(hist.temp,d.temp);
traces=d.traces||[];drawChart();drawScatter();}
if(d.hp){const s=d.hp.state;$("hpstate").textContent=NAMES[s]||"?";$("hpstate").style.color=COL[s]||"#6e7681";
$("hpconf").textContent=`confianza ${d.hp.conf.toFixed(2)}${d.hp.low?" (baja)":""}  &middot;  ${d.hp.total} eventos`;
const cnt=new Array(8).fill(0);for(const[st]of d.hp.tl)cnt[st]++;const tot=d.hp.tl.length||1;
$("dist").innerHTML=cnt.map((n,i)=>n?`<i style="background:${COL[i]};width:${100*n/tot}%" title="${NAMES[i]} ${(100*n/tot).toFixed(0)}%"></i>`:"").join("");
const tl=$("tl");tl.innerHTML="";for(const[st,fl]of d.hp.tl){const i=document.createElement("i");i.style.background=COL[st]||"#6e7681";
i.title=(NAMES[st]||"?")+(fl&8?" (corregido)":fl&1?" (transici&oacute;n)":"");tl.appendChild(i);}
$("hpleg").innerHTML=NAMES.map((n,i)=>`<span><i style="background:${COL[i]}"></i>${n}</span>`).join("");}else{$("hpstate").textContent="sin registro";}
// --- senales del lazo cerrado: anomalia, periodicidades, warden, alertas ---
const A=d.anom,ael=$("anomState");
if(A){const live=A.age<30,col=A.state=="anomalo"?"var(--r)":A.state=="warmup"?"var(--y)":"var(--g)";
ael.textContent=!live?"parado":A.state=="anomalo"?"ANOMALÍA":A.state=="warmup"?"calibrando":"normal";
ael.style.color=live?col:"var(--dim)";
$("anomSub").innerHTML=`z=${A.z.toFixed(1)}&sigma;  &middot;  mse ${A.mse.toFixed(0)} / base ${A.base.toFixed(0)}  &middot;  peor: <b>${A.worst}</b>`;
const zp=Math.min(100,Math.max(2,A.z/6*100));$("anomBar").style.width=zp+"%";$("anomBar").style.background=col;}
else{ael.textContent="sin servicio";ael.style.color="var(--dim)";$("anomSub").textContent="";$("anomBar").style.width="0";}
$("cronAge").innerHTML=(d.cron_age<90)?"":"<span class='dim'>(sin datos)</span>";
$("cron").innerHTML=(d.cron&&d.cron.length)?d.cron.map(c=>`<div><span>${c.f}</span><b>~${c.p.toFixed(1)}s <span class="dim">&times;${c.s}</span></b></div>`).join(""):"<div class='dim'>ninguna detectada</div>";
const W=d.warden;
$("wardenMode").innerHTML=W?`<span style="color:${W.mode=='apply'?'var(--r)':'var(--dim)'}">[${W.mode}]</span>`:"";
$("warden").innerHTML=W?((W.thr&&W.thr.length)?W.thr.map(t=>`<div><span style="color:var(--y)">&#9724; ${t.u}</span><b>${t.f} ${t.h}s</b></div>`).join(""):`<div class='dim'>vigilando &middot; ${W.active} aislamiento(s) activo(s)</div>`):"<div class='dim'>sin servicio</div>";
const al=[];
if(A&&A.state=="anomalo"&&A.age<30)al.push(`&#9888; ANOMAL&Iacute;A detectada (z=${A.z.toFixed(0)}&sigma;, peor: ${A.worst})`);
if(W&&W.active>0)al.push(`&#9724; ${W.active} proceso(s) aislado(s) por el warden`);
if(d.sw&&d.sw.age<300)al.push(`&#8635; rollback de modelo ${d.sw.from} &rarr; ${d.sw.to} (${d.sw.reason}) hace ${d.sw.age.toFixed(0)}s`);
const ab=$("alert");ab.className=al.length?"card full on":"card full";ab.innerHTML=al.length?al.map(a=>`<div>${a}</div>`).join(""):"&nbsp;";}
let es;function connect(ms){if(es)es.close();es=new EventSource("/events?interval="+ms);
es.onmessage=e=>{last=JSON.parse(e.data);if(!paused)render(last);};
es.onerror=()=>{$("status").textContent="reconectando&hellip;";$("status").className="off";};}
$("pause").onclick=()=>{paused=!paused;$("pause").classList.toggle("active",paused);$("pause").innerHTML=paused?"&#9654; reanudar":"&#10073;&#10073; pausa";if(!paused&&last)render(last);};
$("rate").onchange=e=>connect(e.target.value);
document.querySelectorAll(".tabs button").forEach(b=>b.onclick=()=>{document.querySelectorAll(".tabs button").forEach(x=>x.classList.remove("active"));b.classList.add("active");metric=b.dataset.m;if(last)drawChart();});
addEventListener("resize",()=>{drawChart();drawScatter();});connect(500);
</script></body></html>)HTML";

// `opt` se recibe por valor: los hilos van desprendidos (detached) y pueden
// sobrevivir al main en el apagado; una copia evita referenciar su pila.
void handle_connection(int fd, Options opt)
{
    char req[2048];
    const ssize_t got = ::recv(fd, req, sizeof(req) - 1, 0);
    if (got <= 0) {
        ::close(fd);
        return;
    }
    req[got] = '\0';

    // Ruta: segunda palabra de la primera línea ("GET /ruta HTTP/1.1").
    std::string_view r(req, static_cast<size_t>(got));
    const size_t sp1 = r.find(' ');
    const size_t sp2 = sp1 == std::string_view::npos ? sp1 : r.find(' ', sp1 + 1);
    std::string_view path =
        (sp1 != std::string_view::npos && sp2 != std::string_view::npos)
            ? r.substr(sp1 + 1, sp2 - sp1 - 1)
            : std::string_view("/");

    if (path == "/") {
        std::string head = "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                           "Content-Length: " +
                           std::to_string(std::strlen(kHtml)) + "\r\nConnection: close\r\n\r\n";
        send_str(fd, head);
        send_str(fd, kHtml);
        ::close(fd);
        return;
    }
    if (path.rfind("/events", 0) != 0) { // acepta /events y /events?interval=N
        send_str(fd, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        ::close(fd);
        return;
    }
    // El cliente puede pedir su cadencia con ?interval=N (ms, acotado).
    if (const size_t q = path.find("interval="); q != std::string_view::npos) {
        int v = 0;
        std::from_chars(path.data() + q + 9, path.data() + path.size(), v);
        if (v >= 100 && v <= 5000) {
            opt.interval_ms = v;
        }
    }

    // SSE: cabecera y luego un JSON por intervalo hasta que el cliente se vaya.
    send_str(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                 "Cache-Control: no-cache\r\nConnection: close\r\n\r\n");

    Client client;
    bool connected = false;
    std::string log_err;
    auto log = persist::EventLog::open_readonly(opt.log_path, log_err);
    std::vector<persist::EventRecord> events(48);
    unsigned long long prev_cpu_total = 0, prev_cpu_idle = 0;

    while (!g_stop.load(std::memory_order_acquire)) {
        std::string error;
        if (!connected) {
            connected = client.connect(opt.socket_path, error);
        }
        std::optional<Client::Metrics> metrics;
        std::optional<std::vector<Client::Trace>> traces;
        if (connected) {
            metrics = client.query_metrics(error);
            if (!metrics) {
                connected = false;
            } else {
                traces = client.query_traces(error);
            }
        }
        if (!log) {
            log = persist::EventLog::open_readonly(opt.log_path, error);
        }
        size_t n = log ? log->read_recent(events.data(), events.size()) : 0;

        Sys sys;
        read_loadavg(sys);
        read_mem(sys);
        read_cpu(sys, prev_cpu_total, prev_cpu_idle);
        Signals sig;
        read_signals(sig);

        std::string json = build_json(connected, metrics ? &*metrics : nullptr, log.get(),
                                      events.data(), n, read_temp_c(), sys,
                                      traces ? &*traces : nullptr, sig);
        std::string frame = "data: " + json + "\n\n";
        if (!send_str(fd, frame)) {
            break; // el navegador cerró
        }
        timespec ts{opt.interval_ms / 1000, (opt.interval_ms % 1000) * 1000000L};
        ::nanosleep(&ts, nullptr);
    }
    ::close(fd);
}

} // namespace

int main(int argc, char **argv)
{
    Options opt;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        auto next = [&](const char *what) -> const char * {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "p5hrt-web: %s necesita un valor\n", what);
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "-h" || a == "--help") {
            std::printf("p5hrt-web - dashboard web del runtime P5HRT (SSE)\n\n"
                        "  --port N         Puerto HTTP (%u).\n"
                        "  --bind DIR       Interfaz (%s; usa 127.0.0.1 para solo local).\n"
                        "  --socket RUTA    Socket del daemon (%s).\n"
                        "  --log RUTA       Registro de HomePulse (%s).\n"
                        "  --interval-ms N  Cadencia de empuje SSE (%d).\n",
                        opt.port, opt.bind_addr.c_str(), opt.socket_path.c_str(),
                        opt.log_path.c_str(), opt.interval_ms);
            return 0;
        } else if (a == "--port") {
            opt.port = static_cast<uint16_t>(std::atoi(next("--port")));
        } else if (a == "--bind") {
            opt.bind_addr = next("--bind");
        } else if (a == "--socket") {
            opt.socket_path = next("--socket");
        } else if (a == "--log") {
            opt.log_path = next("--log");
        } else if (a == "--interval-ms") {
            opt.interval_ms = std::atoi(next("--interval-ms"));
            if (opt.interval_ms < 100) {
                opt.interval_ms = 100;
            }
        } else {
            std::fprintf(stderr, "p5hrt-web: argumento desconocido '%.*s'\n",
                         static_cast<int>(a.size()), a.data());
            return 2;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    g_listen_fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (g_listen_fd < 0) {
        std::perror("socket");
        return 1;
    }
    int one = 1;
    ::setsockopt(g_listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(opt.port);
    if (::inet_pton(AF_INET, opt.bind_addr.c_str(), &addr.sin_addr) != 1) {
        std::fprintf(stderr, "p5hrt-web: dirección inválida '%s'\n", opt.bind_addr.c_str());
        return 2;
    }
    if (::bind(g_listen_fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        std::perror("bind");
        return 1;
    }
    if (::listen(g_listen_fd, 16) != 0) {
        std::perror("listen");
        return 1;
    }
    std::printf("p5hrt-web escuchando en http://%s:%u  (socket %s)\n", opt.bind_addr.c_str(),
                opt.port, opt.socket_path.c_str());
    std::fflush(stdout);

    while (!g_stop.load(std::memory_order_acquire)) {
        const int conn = ::accept(g_listen_fd, nullptr, nullptr);
        if (conn < 0) {
            if (g_stop.load(std::memory_order_acquire)) {
                break;
            }
            continue;
        }
        // opt copiado al hilo. Si el sistema no puede crear el hilo (limite de
        // hilos/recursos), se cierra la conexion y se sigue sirviendo, en vez de
        // dejar escapar la excepcion y abortar todo el servidor.
        try {
            std::thread(handle_connection, conn, opt).detach();
        } catch (const std::system_error &) {
            ::close(conn);
        }
    }
    ::close(g_listen_fd);
    return 0;
}
