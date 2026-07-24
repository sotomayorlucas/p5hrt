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
#include <unistd.h>

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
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
std::string build_json(bool connected, const Client::Metrics *m, persist::EventLog *log,
                       const persist::EventRecord *events, size_t n, double temp)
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
    j += "}";
    return j;
}

const char *kHtml = R"HTML(<!doctype html><html lang="es"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>p5hrt-web</title><style>
:root{--bg:#0e1116;--card:#171b22;--fg:#e6edf3;--dim:#8b949e;--line:#30363d;
--g:#3fb950;--y:#d29922;--r:#f85149;--c:#39c5cf;--b:#58a6ff}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);
font:14px/1.4 ui-monospace,SFMono-Regular,Menlo,monospace}
header{display:flex;justify-content:space-between;align-items:center;padding:12px 18px;
border-bottom:1px solid var(--line)}h1{font-size:16px;margin:0;letter-spacing:1px}
#status{font-size:12px}.on{color:var(--g)}.off{color:var(--r)}
.wrap{padding:16px;display:grid;gap:14px;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));max-width:1100px;margin:0 auto}
.card{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:12px 14px}
.card h2{margin:0 0 6px;font-size:11px;text-transform:uppercase;letter-spacing:1px;color:var(--dim);font-weight:600}
.big{font-size:28px;font-weight:700}.unit{font-size:13px;color:var(--dim);margin-left:4px}
.sub{font-size:12px;color:var(--dim);margin-top:4px}
.full{grid-column:1/-1}.bar{height:10px;background:#0d1117;border-radius:5px;overflow:hidden;margin-top:8px}
.bar>i{display:block;height:100%;background:var(--c);width:0}
canvas{width:100%;height:180px;display:block}
#tl{display:flex;gap:2px;flex-wrap:wrap;margin-top:8px}#tl>i{width:12px;height:18px;border-radius:2px}
.st{font-size:24px;font-weight:700}.leg{display:flex;gap:10px;flex-wrap:wrap;font-size:11px;color:var(--dim);margin-top:8px}
.leg span{display:inline-flex;align-items:center;gap:4px}.leg i{width:10px;height:10px;border-radius:2px;display:inline-block}
</style></head><body>
<header><h1>P5HRT — panel</h1><div id="status" class="off">desconectado</div></header>
<div class="wrap">
<div class="card"><h2>throughput</h2><div><span id="fps" class="big">–</span><span class="unit">fps</span></div></div>
<div class="card"><h2>ocupación NPU</h2><div><span id="npu" class="big">–</span><span class="unit">%</span></div><div class="bar"><i id="npubar"></i></div></div>
<div class="card"><h2>temp SoC</h2><div><span id="temp" class="big">–</span><span class="unit">°C</span></div></div>
<div class="card"><h2>RSS daemon</h2><div><span id="rss" class="big">–</span><span class="unit">MB</span></div></div>
<div class="card full"><h2>latencia e2e (µs) — p50 / p90 / p99</h2><canvas id="chart"></canvas>
<div class="leg"><span><i style="background:var(--g)"></i>p50 <b id="lp50">–</b></span><span><i style="background:var(--y)"></i>p90 <b id="lp90">–</b></span><span><i style="background:var(--r)"></i>p99 <b id="lp99">–</b></span><span>max <b id="lmax">–</b></span><span>NPU p50/p99 <b id="lnpu">–</b></span></div></div>
<div class="card full"><h2>contadores</h2><div class="sub" id="cnt">–</div></div>
<div class="card full"><h2>HomePulse</h2><div class="st" id="hpstate">–</div><div class="sub" id="hpconf"></div>
<div id="tl"></div><div class="leg" id="hpleg"></div></div>
</div>
<script>
const NAMES=["reposo","compilacion","descarga","actualizacion","transferencia","escaneo","carga_intensiva","desconocido"];
const COL=["#3fb950","#d29922","#39c5cf","#58a6ff","#bc8cff","#ff7b72","#f85149","#6e7681"];
const hist={p50:[],p90:[],p99:[]},MAX=120;
const $=id=>document.getElementById(id);
function drawChart(){const c=$("chart"),dpr=devicePixelRatio||1;const w=c.clientWidth,h=c.clientHeight;
c.width=w*dpr;c.height=h*dpr;const x=c.getContext("2d");x.scale(dpr,dpr);x.clearRect(0,0,w,h);
let mx=1;for(const k of["p50","p90","p99"])for(const v of hist[k])if(v>mx)mx=v;mx*=1.1;
x.strokeStyle="#30363d";x.lineWidth=1;for(let i=0;i<=4;i++){const yy=h*i/4;x.beginPath();x.moveTo(0,yy);x.lineTo(w,yy);x.stroke();
x.fillStyle="#8b949e";x.font="10px monospace";x.fillText(Math.round(mx*(1-i/4)),2,yy+10);}
const cols={p50:"#3fb950",p90:"#d29922",p99:"#f85149"};
for(const k of["p50","p90","p99"]){const a=hist[k];if(a.length<2)continue;x.strokeStyle=cols[k];x.lineWidth=1.5;x.beginPath();
a.forEach((v,i)=>{const px=w*i/(MAX-1),py=h-(v/mx)*h;i?x.lineTo(px,py):x.moveTo(px,py);});x.stroke();}}
function push(a,v){a.push(v);if(a.length>MAX)a.shift();}
const es=new EventSource("/events");
es.onmessage=e=>{const d=JSON.parse(e.data);
$("status").textContent=d.connected?"conectado":"daemon desconectado";$("status").className=d.connected?"on":"off";
if(d.connected){$("fps").textContent=Math.round(d.fps);const np=Math.round(d.npu*100);$("npu").textContent=np;
$("npubar").style.width=np+"%";$("npubar").style.background=np>95?"#f85149":np>75?"#d29922":"#39c5cf";
$("rss").textContent=(d.rss_kb/1024).toFixed(1);
$("lp50").textContent=d.lat.p50;$("lp90").textContent=d.lat.p90;$("lp99").textContent=d.lat.p99;$("lmax").textContent=d.lat.max;
$("lnpu").textContent=d.lat.npu_p50+"/"+d.lat.npu_p99;
const c=d.cnt;$("cnt").textContent=`clientes ${c.clients}  sesiones ${c.sessions}  en vuelo ${c.in_flight}  cola ${c.queue}  ·  enviadas ${c.submitted}  completadas ${c.completed}  fallidas ${c.failed}  overflow ${c.overflow}`;
push(hist.p50,d.lat.p50);push(hist.p90,d.lat.p90);push(hist.p99,d.lat.p99);drawChart();}
$("temp").textContent=d.temp?d.temp.toFixed(1):"–";
if(d.hp){const s=d.hp.state;$("hpstate").textContent=NAMES[s]||"?";$("hpstate").style.color=COL[s]||"#6e7681";
$("hpconf").textContent=`confianza ${d.hp.conf.toFixed(2)}${d.hp.low?" (baja)":""}  ·  ${d.hp.total} eventos`;
const tl=$("tl");tl.innerHTML="";for(const[st,fl]of d.hp.tl){const i=document.createElement("i");i.style.background=COL[st]||"#6e7681";
i.title=(NAMES[st]||"?")+(fl&8?" (corregido)":fl&1?" (transición)":"");tl.appendChild(i);}
$("hpleg").innerHTML=NAMES.map((n,i)=>`<span><i style="background:${COL[i]}"></i>${n}</span>`).join("");}
else{$("hpstate").textContent="sin registro";}};
es.onerror=()=>{$("status").textContent="reconectando…";$("status").className="off";};
addEventListener("resize",drawChart);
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
    if (path != "/events") {
        send_str(fd, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        ::close(fd);
        return;
    }

    // SSE: cabecera y luego un JSON por intervalo hasta que el cliente se vaya.
    send_str(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                 "Cache-Control: no-cache\r\nConnection: close\r\n\r\n");

    Client client;
    bool connected = false;
    std::string log_err;
    auto log = persist::EventLog::open_readonly(opt.log_path, log_err);
    std::vector<persist::EventRecord> events(48);

    while (!g_stop.load(std::memory_order_acquire)) {
        std::string error;
        if (!connected) {
            connected = client.connect(opt.socket_path, error);
        }
        std::optional<Client::Metrics> metrics;
        if (connected) {
            metrics = client.query_metrics(error);
            if (!metrics) {
                connected = false;
            }
        }
        if (!log) {
            log = persist::EventLog::open_readonly(opt.log_path, error);
        }
        size_t n = log ? log->read_recent(events.data(), events.size()) : 0;

        std::string json = build_json(connected, metrics ? &*metrics : nullptr, log.get(),
                                      events.data(), n, read_temp_c());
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
        std::thread(handle_connection, conn, opt).detach(); // opt copiado al hilo
    }
    ::close(g_listen_fd);
    return 0;
}
