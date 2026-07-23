// Pruebas de la observabilidad de MVP 3: histograma, trazado y métricas.

#include "p5hrt/histogram.hpp"
#include "p5hrt/metrics.hpp"
#include "p5hrt/resource_usage.hpp"
#include "p5hrt/trace.hpp"

#include <cstdio>
#include <vector>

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

void test_histogram()
{
    section("histograma: percentiles aproximados");

    LatencyHistogram h;
    CHECK(h.count() == 0);
    CHECK(h.percentile_ns(0.5) == 0);

    // 1000 valores de 1000 ns exactos: percentiles alrededor de 1000.
    for (int i = 0; i < 1000; ++i) {
        h.add(1000);
    }
    CHECK(h.count() == 1000);
    CHECK(h.min_ns() == 1000);
    CHECK(h.max_ns() == 1000);
    CHECK(static_cast<int>(h.mean_ns()) == 1000);
    // 1000 cae en el cubo del bit 9 (512..1023); el límite inferior es 512, pero
    // no baja del mínimo observado (1000).
    CHECK(h.percentile_ns(0.5) == 1000);

    // Distribución amplia: la mayoría a 1 us, unos pocos a 1 s.
    LatencyHistogram h2;
    for (int i = 0; i < 990; ++i) {
        h2.add(1000); // 1 us
    }
    for (int i = 0; i < 10; ++i) {
        h2.add(1'000'000'000); // 1 s
    }
    const uint64_t p50 = h2.percentile_ns(0.5);
    const uint64_t p99 = h2.percentile_ns(0.99);
    std::printf("  p50=%llu ns  p99=%llu ns  max=%llu ns\n", (unsigned long long)p50,
                (unsigned long long)p99, (unsigned long long)h2.max_ns());
    CHECK(p50 < 100000);              // el p50 está en la zona de 1 us
    CHECK(p99 >= 100'000'000);        // el p99 ya está en la cola de 1 s
    CHECK(h2.max_ns() == 1'000'000'000);

    // merge suma los dos.
    LatencyHistogram m;
    m.merge(h);
    m.merge(h2);
    CHECK(m.count() == h.count() + h2.count());
    CHECK(m.max_ns() == 1'000'000'000);
}

TraceRecord make_trace(uint64_t id, uint32_t client, uint32_t model, uint64_t base)
{
    TraceRecord t;
    t.request_id = id;
    t.client_id = client;
    t.model_id = model;
    t.status = 0;
    t.capture_ns = base;
    t.enqueue_ns = base + 100;
    t.schedule_ns = base + 300;   // cola 200
    t.submit_ns = base + 350;
    t.complete_ns = base + 1350;  // inferencia 1000
    return t;
}

void test_trace_stages()
{
    section("trazado: etapas de una solicitud");

    const TraceRecord t = make_trace(1, 2, 3, 10000);
    CHECK(t.capture_to_enqueue_ns() == 100);
    CHECK(t.queue_ns() == 200);
    CHECK(t.dispatch_ns() == 50);
    CHECK(t.inference_ns() == 1000);
    CHECK(t.total_ns() == 1350); // captura -> fin
    // Marcas fuera de orden dan 0, no un valor envuelto.
    TraceRecord bad;
    bad.capture_ns = 500;
    bad.complete_ns = 100;
    CHECK(bad.total_ns() == 0);
}

void test_trace_buffer()
{
    section("trazado: anillo de trazas recientes");

    TraceBuffer buffer(4);
    for (uint64_t i = 1; i <= 6; ++i) {
        buffer.record(make_trace(i, 1, 1, i * 1000));
    }
    CHECK(buffer.total_recorded() == 6);

    // Solo se retienen las 4 más recientes (3,4,5,6); 1 y 2 se perdieron.
    TraceRecord out[8];
    const size_t n = buffer.recent(out, 8);
    CHECK(n == 4);
    CHECK(out[0].request_id == 6); // la más reciente primero
    CHECK(out[1].request_id == 5);
    CHECK(out[3].request_id == 3);

    TraceRecord found;
    CHECK(buffer.find(5, found) && found.request_id == 5);
    CHECK(!buffer.find(1, found)); // ya no está
    CHECK(!buffer.find(999, found));
}

void test_metrics_per_client_model()
{
    section("metricas por cliente y modelo");

    MetricsTable table(16);
    // Cliente 1 modelo 1: 3 completadas. Cliente 2 modelo 1: 1 completada, 1
    // fallida. Cliente 1 modelo 2: 1 rechazada.
    for (uint64_t i = 0; i < 3; ++i) {
        table.on_submit(1, 1);
        table.on_complete(make_trace(i, 1, 1, i * 10000));
    }
    table.on_submit(2, 1);
    TraceRecord ok = make_trace(100, 2, 1, 0);
    table.on_complete(ok);
    table.on_submit(2, 1);
    TraceRecord fail = make_trace(101, 2, 1, 0);
    fail.status = -5;
    table.on_complete(fail);
    table.on_reject(1, 2);

    const MetricsEntry *c1m1 = table.find(1, 1);
    CHECK(c1m1 != nullptr);
    CHECK(c1m1->submitted == 3 && c1m1->completed == 3 && c1m1->failed == 0);
    CHECK(c1m1->inference.count() == 3);
    CHECK(c1m1->queue.percentile_ns(0.5) >= 100); // cola ~200 ns

    const MetricsEntry *c2m1 = table.find(2, 1);
    CHECK(c2m1 != nullptr);
    CHECK(c2m1->completed == 1 && c2m1->failed == 1);

    const MetricsEntry *c1m2 = table.find(1, 2);
    CHECK(c1m2 != nullptr && c1m2->rejected == 1);

    CHECK(table.find(9, 9) == nullptr); // par no visto
    CHECK(table.pairs() == 3);

    // Agregado global.
    const MetricsEntry all = table.aggregate();
    CHECK(all.completed == 4);
    CHECK(all.failed == 1);
    CHECK(all.rejected == 1);
    CHECK(all.inference.count() == 5); // 3 + 2 completadas (ok y fail cuentan latencia)
    std::printf("  pares=%zu  global: completadas=%llu fallidas=%llu inferencia p50=%llu ns\n",
                table.pairs(), (unsigned long long)all.completed, (unsigned long long)all.failed,
                (unsigned long long)all.inference.percentile_ns(0.5));

    std::vector<MetricsEntry> snap;
    CHECK(table.snapshot(snap) == 3);
}

void test_no_allocation()
{
    section("observabilidad: sin asignaciones en regimen");

    TraceBuffer buffer(1024);
    MetricsTable table(64);
    // Calentamiento: crea todos los pares y llena el anillo una vez.
    for (uint64_t i = 0; i < 2000; ++i) {
        const uint32_t client = static_cast<uint32_t>(i % 8) + 1;
        const uint32_t model = static_cast<uint32_t>(i % 4) + 1;
        table.on_submit(client, model);
        TraceRecord t = make_trace(i, client, model, i * 1000);
        table.on_complete(t);
        buffer.record(t);
    }

    const ResourceUsage before = sample_resource_usage();
    for (uint64_t i = 0; i < 200000; ++i) {
        const uint32_t client = static_cast<uint32_t>(i % 8) + 1;
        const uint32_t model = static_cast<uint32_t>(i % 4) + 1;
        table.on_submit(client, model);
        TraceRecord t = make_trace(i, client, model, i * 1000);
        table.on_complete(t);
        buffer.record(t);
    }
    const ResourceUsage delta = sample_resource_usage() - before;
    std::printf("  delta heap=%lld bytes tras 200000 registros\n",
                static_cast<long long>(delta.heap_bytes));
    CHECK(delta.heap_bytes == 0);
}

} // namespace

int main()
{
    test_histogram();
    test_trace_stages();
    test_trace_buffer();
    test_metrics_per_client_model();
    test_no_allocation();

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
