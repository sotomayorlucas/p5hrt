// Pruebas de la fuente de telemetría.
//
// compute_features se prueba con snapshots sintéticos de deltas conocidos: un
// intervalo con CPU toda ocupada da 100 %, 1000 sectores en un segundo dan
// 512000 bytes/s, y asi. El lector de /proc se prueba contra la máquina real:
// no se puede fijar el valor exacto, pero si que todo salga finito y en rango.

#include "p5hrt/clock.hpp"
#include "p5hrt/stream/telemetry.hpp"

#include <cmath>
#include <cstdio>
#include <ctime>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("  FALLO %s:%d  %s\n", __FILE__, __LINE__, #condition);                    \
        }                                                                                          \
    } while (false)

void section(const char *name) { std::printf("\n== %s\n", name); }

using namespace p5hrt;
using namespace p5hrt::stream;

bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

void test_compute_rates()
{
    section("features: rates a partir de deltas conocidos");

    TelemetrySnapshot prev{};
    TelemetrySnapshot curr{};
    // Intervalo de exactamente un segundo.
    prev.timestamp_ns = 1000000000ULL;
    curr.timestamp_ns = 2000000000ULL;

    // CPU: 100 jiffies de sistema, 0 idle -> 100 % ocupada, 100 % sistema.
    prev.cpu_system = 0;
    curr.cpu_system = 100;
    prev.cpu_idle = 0;
    curr.cpu_idle = 0;
    // Disco: 1000 sectores leidos, 2000 escritos en 1 s.
    prev.disk_read_sectors = 5000;
    curr.disk_read_sectors = 6000;
    prev.disk_write_sectors = 0;
    curr.disk_write_sectors = 2000;
    // Red: 1 MB rx, 0.5 MB tx en 1 s.
    prev.net_rx_bytes = 0;
    curr.net_rx_bytes = 1000000;
    prev.net_tx_bytes = 100;
    curr.net_tx_bytes = 500100;
    // Forks y ctxt.
    prev.forks = 10;
    curr.forks = 60; // 50 forks/s
    prev.ctxt = 0;
    curr.ctxt = 12345;
    // Gauges.
    curr.load1 = 3.5;
    curr.mem_total_kb = 1000;
    curr.mem_available_kb = 250; // 75 % usado
    curr.proc_count = 300;
    curr.procs_running = 4;
    curr.tcp_conn_count = 42;
    curr.thermal_c = 61.5;

    float f[kTelemetryFeatureCount];
    compute_features(prev, curr, f);

    CHECK(near(f[kCpuBusyPct], 100.0F, 0.01F));
    CHECK(near(f[kCpuSystemPct], 100.0F, 0.01F));
    CHECK(near(f[kCpuUserPct], 0.0F, 0.01F));
    CHECK(near(f[kCpuIowaitPct], 0.0F, 0.01F));
    CHECK(near(f[kDiskReadBps], 1000.0F * 512.0F, 1.0F));
    CHECK(near(f[kDiskWriteBps], 2000.0F * 512.0F, 1.0F));
    CHECK(near(f[kNetRxBps], 1000000.0F, 1.0F));
    CHECK(near(f[kNetTxBps], 500000.0F, 1.0F));
    CHECK(near(f[kForkRate], 50.0F, 0.01F));
    CHECK(near(f[kCtxtRate], 12345.0F, 1.0F));
    CHECK(near(f[kLoad1], 3.5F, 0.001F));
    CHECK(near(f[kMemUsedPct], 75.0F, 0.01F));
    CHECK(near(f[kProcCount], 300.0F, 0.5F));
    CHECK(near(f[kProcsRunning], 4.0F, 0.5F));
    CHECK(near(f[kTcpConnCount], 42.0F, 0.5F));
    CHECK(near(f[kThermalC], 61.5F, 0.01F));
}

void test_half_utilisation()
{
    section("features: CPU medio ocupada");
    TelemetrySnapshot prev{};
    TelemetrySnapshot curr{};
    prev.timestamp_ns = 0;
    curr.timestamp_ns = 1000000000ULL;
    // 50 busy (user), 50 idle -> 50 % ocupada, 50 % usuario.
    curr.cpu_user = 50;
    curr.cpu_idle = 50;
    float f[kTelemetryFeatureCount];
    compute_features(prev, curr, f);
    CHECK(near(f[kCpuBusyPct], 50.0F, 0.01F));
    CHECK(near(f[kCpuUserPct], 50.0F, 0.01F));
}

void test_zero_and_negative_dt()
{
    section("features: dt cero o contadores hacia atrás no rompen");
    TelemetrySnapshot prev{};
    TelemetrySnapshot curr{};
    // Mismo timestamp: dt = 0, los rates deben ser cero, no infinito ni NaN.
    prev.timestamp_ns = 1000;
    curr.timestamp_ns = 1000;
    prev.net_rx_bytes = 0;
    curr.net_rx_bytes = 999999;
    float f[kTelemetryFeatureCount];
    compute_features(prev, curr, f);
    CHECK(f[kNetRxBps] == 0.0F);
    for (uint32_t i = 0; i < kTelemetryFeatureCount; ++i) {
        CHECK(std::isfinite(f[i]));
    }

    // Contador que retrocede (reinicio del sistema): rate cero, no negativo.
    curr.timestamp_ns = 2000000000ULL + prev.timestamp_ns;
    curr.net_rx_bytes = 0;
    prev.net_rx_bytes = 500;
    compute_features(prev, curr, f);
    CHECK(f[kNetRxBps] == 0.0F);
}

void test_real_proc_read()
{
    section("lector: valores reales de /proc finitos y en rango");

    TelemetryReader reader;
    std::printf("  disco=%s  interfaz=%s\n", reader.disk_device().c_str(),
                reader.net_interface().c_str());

    TelemetrySnapshot first{};
    CHECK(reader.read(first));
    first.timestamp_ns = monotonic_ns();

    // Un poco de trabajo entre lecturas para que haya deltas no triviales.
    volatile uint64_t sink = 0;
    for (uint64_t i = 0; i < 20000000; ++i) {
        sink += i;
    }
    (void)sink;
    timespec pause{0, 150000000}; // 150 ms
    nanosleep(&pause, nullptr);

    TelemetrySnapshot second{};
    CHECK(reader.read(second));
    second.timestamp_ns = monotonic_ns();

    float f[kTelemetryFeatureCount];
    compute_features(first, second, f);

    for (uint32_t i = 0; i < kTelemetryFeatureCount; ++i) {
        CHECK(std::isfinite(f[i]));
    }
    // Rangos plausibles.
    CHECK(f[kCpuBusyPct] >= 0.0F && f[kCpuBusyPct] <= 100.01F);
    CHECK(f[kCpuUserPct] >= 0.0F && f[kCpuUserPct] <= 100.01F);
    CHECK(f[kMemUsedPct] >= 0.0F && f[kMemUsedPct] <= 100.01F);
    CHECK(f[kProcCount] > 0.0F);       // seguro que hay procesos
    CHECK(f[kThermalC] > 0.0F);        // el Pi 5 siempre reporta temperatura
    CHECK(f[kThermalC] < 120.0F);      // y por debajo de la fusión
    CHECK(f[kTcpConnCount] >= 0.0F);
    CHECK(f[kDiskReadBps] >= 0.0F);
    CHECK(f[kNetRxBps] >= 0.0F);

    std::printf("  cpu=%.1f%% user=%.1f%% sys=%.1f%% iowait=%.1f%% load=%.2f mem=%.1f%%\n",
                f[kCpuBusyPct], f[kCpuUserPct], f[kCpuSystemPct], f[kCpuIowaitPct], f[kLoad1],
                f[kMemUsedPct]);
    std::printf("  disco r/w=%.0f/%.0f B/s  red rx/tx=%.0f/%.0f B/s\n", f[kDiskReadBps],
                f[kDiskWriteBps], f[kNetRxBps], f[kNetTxBps]);
    std::printf("  procs=%.0f forks/s=%.1f ctxt/s=%.0f running=%.0f tcp=%.0f temp=%.1fC\n",
                f[kProcCount], f[kForkRate], f[kCtxtRate], f[kProcsRunning], f[kTcpConnCount],
                f[kThermalC]);
}

void test_source_mapping()
{
    section("fuentes: nombres únicos y mapa feature->fuente coherente");

    // Cada fuente tiene un nombre no vacío y distinto.
    for (uint32_t a = 0; a < kTelemetrySourceCount; ++a) {
        const std::string_view na = source_name(static_cast<TelemetrySource>(a));
        CHECK(!na.empty() && na != "?");
        for (uint32_t b = a + 1; b < kTelemetrySourceCount; ++b) {
            CHECK(na != source_name(static_cast<TelemetrySource>(b)));
        }
    }

    // Toda feature mapea a una fuente válida.
    for (uint32_t i = 0; i < kTelemetryFeatureCount; ++i) {
        CHECK(source_of_feature(i) < kTelemetrySourceCount);
    }

    // disable_by_name apaga la fuente correcta y rechaza nombres desconocidos.
    SourceSet set = SourceSet::all();
    CHECK(set.disable_by_name("disk"));
    CHECK(!set.is_on(kSourceDisk));
    CHECK(set.is_on(kSourceCpu));
    CHECK(!set.disable_by_name("inexistente"));
}

// Lee /proc con una sola fuente encendida y comprueba que solo las features de
// esa fuente pueden ser no nulas: apagar una fuente anula exactamente su aporte.
void test_source_toggle_isolates()
{
    section("fuentes: apagar una fuente deja a cero solo sus features");

    for (uint32_t s = 0; s < kTelemetrySourceCount; ++s) {
        const auto only = static_cast<TelemetrySource>(s);
        SourceSet set = SourceSet::none();
        set.set(only, true);
        TelemetryReader reader(detect_default_disk(), detect_default_interface(), set);

        TelemetrySnapshot a{};
        a.timestamp_ns = 1000000000ULL;
        reader.read(a);
        TelemetrySnapshot b{};
        b.timestamp_ns = 2000000000ULL;
        reader.read(b);
        // Reponer timestamps que read() pone a cero.
        a.timestamp_ns = 1000000000ULL;
        b.timestamp_ns = 2000000000ULL;

        float f[kTelemetryFeatureCount];
        compute_features(a, b, f);

        for (uint32_t i = 0; i < kTelemetryFeatureCount; ++i) {
            const bool belongs = source_of_feature(i) == only;
            if (!belongs) {
                CHECK(f[i] == 0.0F); // feature de otra fuente: forzosamente cero
            }
        }
    }
}

} // namespace

int main()
{
    test_compute_rates();
    test_half_utilisation();
    test_zero_and_negative_dt();
    test_source_mapping();
    test_source_toggle_isolates();
    test_real_proc_read();

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
