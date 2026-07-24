// Prueba de integración del despachador multimodelo: valida que planificador,
// backends, trazado y métricas componen correctamente, con múltiples clientes y
// modelos, sin el dispositivo. Las latencias las simula el mock backend y el
// test avanza el reloj de forma determinista.

#include "p5hrt/engine/engine.hpp"
#include "p5hrt/resource_usage.hpp"

#include "mock_backend.hpp"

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
using namespace p5hrt::engine;
using p5hrt::engine::test::MockBackend;

// Arnés de simulación: reloj explícito, backends mock, y las trazas de
// resultado recogidas por orden de finalización.
struct Sim {
    Engine engine;
    std::vector<MockBackend *> backends;
    std::vector<TraceRecord> results;

    explicit Sim(const Engine::Config &config) : engine(config)
    {
        engine.on_result([this](const TraceRecord &r) { results.push_back(r); });
    }

    void add(MockBackend *b)
    {
        backends.push_back(b);
        engine.add_backend(b);
    }

    Engine::StepResult tick(uint64_t now)
    {
        for (MockBackend *b : backends) {
            b->set_now(now);
        }
        return engine.step(now);
    }

    // Avanza el reloj en pasos hasta `until`, corriendo un step por paso.
    void run(uint64_t from, uint64_t until, uint64_t step)
    {
        for (uint64_t t = from; t <= until; t += step) {
            tick(t);
        }
    }
};

Submission sub(uint64_t id, uint32_t client, uint32_t model, uint8_t priority, uint64_t now,
               uint64_t deadline = 0)
{
    Submission s;
    s.request_id = id;
    s.client_id = client;
    s.model_id = model;
    s.priority = priority;
    s.capture_ns = now;
    s.enqueue_ns = now;
    s.deadline_ns = deadline;
    return s;
}

void test_two_clients_two_models()
{
    section("dos clientes, dos modelos, concurrentes");

    Engine::Config cfg;
    Sim sim(cfg);
    MockBackend model_a(1, 2, 1000); // modelo 1, 2 en vuelo, 1 us
    MockBackend model_b(2, 2, 2000); // modelo 2, 2 en vuelo, 2 us
    sim.add(&model_a);
    sim.add(&model_b);
    sim.engine.set_client_quota(1, 8);
    sim.engine.set_client_quota(2, 8);

    // Cliente 1 usa el modelo 1; cliente 2 el modelo 2. 10 solicitudes cada uno.
    uint64_t id = 1;
    for (int i = 0; i < 10; ++i) {
        CHECK(sim.engine.submit(sub(id++, 1, 1, 5, 0)));
        CHECK(sim.engine.submit(sub(id++, 2, 2, 5, 0)));
    }

    sim.run(0, 100000, 500);

    // Las 20 terminaron.
    CHECK(sim.results.size() == 20);
    int c1 = 0;
    int c2 = 0;
    for (const TraceRecord &r : sim.results) {
        CHECK(r.ok());
        if (r.client_id == 1) {
            CHECK(r.model_id == 1);
            ++c1;
        }
        if (r.client_id == 2) {
            CHECK(r.model_id == 2);
            ++c2;
        }
    }
    CHECK(c1 == 10 && c2 == 10);

    // Métricas por cliente y modelo.
    const MetricsEntry *m1 = sim.engine.metrics().find(1, 1);
    const MetricsEntry *m2 = sim.engine.metrics().find(2, 2);
    CHECK(m1 != nullptr && m1->completed == 10);
    CHECK(m2 != nullptr && m2->completed == 10);
    // La latencia de inferencia del modelo 2 (2 us) supera a la del 1 (1 us).
    CHECK(m2->inference.mean_ns() > m1->inference.mean_ns());
    std::printf("  modelo1 inferencia media=%.0f ns, modelo2=%.0f ns\n", m1->inference.mean_ns(),
                m2->inference.mean_ns());
}

void test_priority_end_to_end()
{
    section("la prioridad ordena las finalizaciones");

    Engine::Config cfg;
    Sim sim(cfg);
    MockBackend model(1, 1, 1000); // capacidad 1: sale de una en una
    sim.add(&model);
    sim.engine.set_client_quota(1, 16);

    // Todas llegan a la vez, distinta prioridad. Con capacidad 1, se completan
    // en orden de prioridad.
    sim.engine.submit(sub(1, 1, 1, 1, 0));
    sim.engine.submit(sub(2, 1, 1, 9, 0));
    sim.engine.submit(sub(3, 1, 1, 5, 0));
    sim.engine.submit(sub(4, 1, 1, 7, 0));

    sim.run(0, 20000, 200);

    CHECK(sim.results.size() == 4);
    // Orden de finalización por prioridad descendente: 9, 7, 5, 1.
    CHECK(sim.results[0].request_id == 2);
    CHECK(sim.results[1].request_id == 4);
    CHECK(sim.results[2].request_id == 3);
    CHECK(sim.results[3].request_id == 1);
    std::printf("  orden de finalizacion: %llu %llu %llu %llu\n",
                (unsigned long long)sim.results[0].request_id,
                (unsigned long long)sim.results[1].request_id,
                (unsigned long long)sim.results[2].request_id,
                (unsigned long long)sim.results[3].request_id);
}

void test_slow_client_isolation()
{
    section("un cliente lento no bloquea a los demas");

    Engine::Config cfg;
    Sim sim(cfg);
    MockBackend model(1, 4, 1000);
    sim.add(&model);
    sim.engine.set_client_quota(1, 1); // cliente 1 limitado a 1 en vuelo
    sim.engine.set_client_quota(2, 4);

    // Cliente 1 inunda con prioridad alta; cliente 2, prioridad baja.
    uint64_t id = 1;
    for (int i = 0; i < 20; ++i) {
        sim.engine.submit(sub(id++, 1, 1, 9, 0));
    }
    for (int i = 0; i < 20; ++i) {
        sim.engine.submit(sub(id++, 2, 1, 2, 0));
    }

    // Correr solo un rato -no hasta drenar todo, que igualaría los conteos-: a
    // mitad de camino el cliente 2 debe ir por delante. Con capacidad 4 y cuota
    // 1 para el cliente 1, el 1 usa un slot y el 2 los otros tres, así que por
    // cada finalización del 1 hay unas tres del 2.
    sim.run(0, 3000, 500);

    int c1 = 0;
    int c2 = 0;
    for (const TraceRecord &r : sim.results) {
        if (r.client_id == 1) {
            ++c1;
        } else {
            ++c2;
        }
    }
    std::printf("  cliente1 (cuota 1) completo %d, cliente2 (cuota 4) completo %d\n", c1, c2);
    CHECK(c2 > 0); // el cliente lento/limitado no bloqueó al 2
    CHECK(c2 > c1);
}

void test_anti_starvation_end_to_end()
{
    section("el despachador no deja morir de hambre a la prioridad baja");

    Engine::Config cfg;
    Sim sim(cfg);
    MockBackend model(1, 1, 1000);
    sim.add(&model);
    sim.engine.set_client_quota(1, 16);
    sim.engine.set_client_quota(2, 16);

    // Cliente 1: una solicitud de prioridad 1 que llega al principio.
    sim.engine.submit(sub(1, 1, 1, 1, 0));

    // Cliente 2: un goteo constante de prioridad 8. Sin envejecimiento, la de
    // prioridad 1 nunca correría. Con el peso interno (16 escalones por nivel) y
    // cuanto de 10 ms, salvar 7 niveles cuesta ~1.12 s, así que se corre hasta
    // 1.5 s en pasos de 20 ms.
    uint64_t id = 100;
    bool low_ran = false;
    for (uint64_t t = 0; t <= 1'500'000'000 && !low_ran; t += 20'000'000) {
        sim.engine.submit(sub(id++, 2, 1, 8, t));
        sim.tick(t);
        for (const TraceRecord &r : sim.results) {
            if (r.request_id == 1) {
                low_ran = true;
            }
        }
    }
    CHECK(low_ran);
}

void test_tracing()
{
    section("trazado: cada solicitud seguible de captura a resultado");

    Engine::Config cfg;
    Sim sim(cfg);
    MockBackend model(1, 2, 3000);
    sim.add(&model);
    sim.engine.set_client_quota(1, 8);

    sim.engine.submit(sub(42, 1, 1, 5, 1000)); // capturada en t=1000
    // El reloj arranca en la captura: submit no puede ser anterior a ella.
    sim.run(1000, 21000, 500);

    TraceRecord t;
    CHECK(sim.engine.traces().find(42, t));
    CHECK(t.request_id == 42);
    CHECK(t.capture_ns == 1000);
    CHECK(t.complete_ns > t.submit_ns);
    CHECK(t.inference_ns() == 3000);      // la latencia del modelo
    CHECK(t.total_ns() >= t.inference_ns()); // captura->fin incluye la inferencia
    std::printf("  traza 42: total=%llu ns (cola=%llu, inferencia=%llu)\n",
                (unsigned long long)t.total_ns(), (unsigned long long)t.queue_ns(),
                (unsigned long long)t.inference_ns());
}

void test_backend_failure()
{
    section("fallo del backend: error contado, cuota liberada");

    Engine::Config cfg;
    Sim sim(cfg);
    MockBackend model(1, 2, 1000);
    sim.add(&model);
    sim.engine.set_client_quota(1, 8);

    model.fail_next(2); // las dos primeras finalizaciones fallan
    for (uint64_t i = 1; i <= 5; ++i) {
        sim.engine.submit(sub(i, 1, 1, 5, 0));
    }
    sim.run(0, 20000, 500);

    CHECK(sim.results.size() == 5);
    int failed = 0;
    int ok = 0;
    for (const TraceRecord &r : sim.results) {
        r.ok() ? ++ok : ++failed;
    }
    CHECK(failed == 2 && ok == 3);
    const MetricsEntry *m = sim.engine.metrics().find(1, 1);
    CHECK(m != nullptr && m->failed == 2 && m->completed == 3);
    std::printf("  %d fallidas, %d correctas\n", failed, ok);
}

void test_queue_full_reject()
{
    section("cola llena: rechazo contabilizado");
    Engine::Config cfg;
    cfg.queue_capacity = 4;
    Sim sim(cfg);
    MockBackend model(1, 1, 100000); // lento, para que se acumule cola
    sim.add(&model);
    sim.engine.set_client_quota(1, 16);

    int accepted = 0;
    for (uint64_t i = 1; i <= 10; ++i) {
        if (sim.engine.submit(sub(i, 1, 1, 5, 0))) {
            ++accepted;
        }
    }
    // Sin correr ningún step, solo caben queue_capacity en el planificador.
    CHECK(accepted == 4);
    const MetricsEntry *m = sim.engine.metrics().find(1, 1);
    CHECK(m != nullptr && m->rejected == 6);
}

void test_no_allocation()
{
    section("despachador: sin asignaciones en regimen");

    Engine::Config cfg;
    Sim sim(cfg);
    MockBackend model(1, 4, 1000);
    sim.add(&model);
    sim.engine.set_client_quota(1, 16);
    sim.engine.on_result([](const TraceRecord &) {}); // sin acumular resultados

    // Calentamiento.
    uint64_t id = 1;
    for (uint64_t t = 0; t < 100000; t += 500) {
        const uint8_t pr = static_cast<uint8_t>(id % 8);
        sim.engine.submit(sub(id++, 1, 1, pr, t));
        sim.tick(t);
    }

    const ResourceUsage before = sample_resource_usage();
    for (uint64_t t = 100000; t < 5100000; t += 500) {
        const uint8_t pr = static_cast<uint8_t>(id % 8);
        sim.engine.submit(sub(id++, 1, 1, pr, t));
        sim.tick(t);
    }
    const ResourceUsage delta = sample_resource_usage() - before;
    std::printf("  delta heap=%lld bytes tras 10000 ciclos submit/step\n",
                static_cast<long long>(delta.heap_bytes));
    CHECK(delta.heap_bytes == 0);
}

} // namespace

int main()
{
    test_two_clients_two_models();
    test_priority_end_to_end();
    test_slow_client_isolation();
    test_anti_starvation_end_to_end();
    test_tracing();
    test_backend_failure();
    test_queue_full_reject();
    test_no_allocation();

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
