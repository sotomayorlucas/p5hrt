// Pruebas del planificador multimodelo.
//
// Verifican los criterios de salida de MVP 3 que son lógica pura: la prioridad
// tiene efecto, un cliente en su cuota no bloquea a los demás, el planificador
// evita starvation por envejecimiento, y las decisiones son deterministas
// independientemente del orden de inserción.

#include "p5hrt/resource_usage.hpp"
#include "p5hrt/scheduler/scheduler.hpp"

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

using namespace p5hrt::scheduler;

constexpr uint64_t kMs = 1'000'000;

Request make(uint64_t id, uint8_t priority, uint32_t client, uint32_t model, uint64_t enqueue_ns,
             uint64_t deadline_ns = 0)
{
    Request r;
    r.id = id;
    r.priority = priority;
    r.client_id = client;
    r.model_id = model;
    r.enqueue_ns = enqueue_ns;
    r.deadline_ns = deadline_ns;
    return r;
}

void test_priority_effect()
{
    section("la prioridad tiene efecto");

    Scheduler s(16);
    // Tres solicitudes del mismo cliente y modelo, distinta prioridad, misma
    // llegada. Deben salir de mayor a menor prioridad.
    s.submit(make(1, 2, 1, 1, 0));
    s.submit(make(2, 9, 1, 1, 0));
    s.submit(make(3, 5, 1, 1, 0));
    // Cuota amplia para que la cuota no interfiera con este test.
    s.set_client_quota(1, 16);

    Request out;
    CHECK(s.pick(0, 1, out) && out.id == 2); // prioridad 9
    CHECK(s.pick(0, 1, out) && out.id == 3); // prioridad 5
    CHECK(s.pick(0, 1, out) && out.id == 1); // prioridad 2
    CHECK(!s.pick(0, 1, out));               // no quedan
}

void test_fifo_within_priority()
{
    section("FIFO dentro de la misma prioridad");

    Scheduler s(16);
    s.set_client_quota(1, 16);
    // Misma prioridad, distinto orden de llegada; insertadas fuera de orden.
    s.submit(make(10, 5, 1, 1, 300 * kMs));
    s.submit(make(11, 5, 1, 1, 100 * kMs));
    s.submit(make(12, 5, 1, 1, 200 * kMs));

    Request out;
    CHECK(s.pick(400 * kMs, 1, out) && out.id == 11); // llegó primero
    CHECK(s.pick(400 * kMs, 1, out) && out.id == 12);
    CHECK(s.pick(400 * kMs, 1, out) && out.id == 10);
}

void test_anti_starvation()
{
    section("envejecimiento: rescata a la solicitud postergada");

    Scheduler s(16);
    s.set_client_quota(1, 16);

    // Una de prioridad baja que llegó pronto.
    s.submit(make(1, 1, 1, 1, 0));

    // Un goteo de solicitudes de prioridad alta que van llegando. Sin
    // envejecimiento, la de prioridad 1 no correría nunca. Con envejecimiento,
    // en algún momento su prioridad efectiva supera a las frescas de prioridad 5.
    uint64_t now = 0;
    bool low_ran = false;
    for (int i = 0; i < 200 && !low_ran; ++i) {
        now += 20 * kMs;
        s.submit(make(1000 + i, 5, 1, 1, now));
        Request out;
        if (s.pick(now, 1, out)) {
            if (out.id == 1) {
                low_ran = true;
                std::printf("  la de prioridad 1 corrio tras esperar %llu ms\n",
                            static_cast<unsigned long long>(now / kMs));
            }
            s.complete(out.client_id);
        }
    }
    CHECK(low_ran); // no murió de hambre
}

void test_client_quota_isolation()
{
    section("un cliente en su cuota no bloquea a los demas");

    Scheduler s(64);
    // Cliente 1 (lento) con cuota 1; cliente 2 con cuota amplia.
    s.set_client_quota(1, 1);
    s.set_client_quota(2, 8);

    // El cliente 1 inunda con prioridad alta; el cliente 2 tiene prioridad baja.
    for (uint64_t i = 0; i < 10; ++i) {
        s.submit(make(100 + i, 9, 1, 1, 0));
    }
    for (uint64_t i = 0; i < 10; ++i) {
        s.submit(make(200 + i, 3, 2, 1, 0));
    }

    // El cliente 1, pese a mayor prioridad, solo puede tener 1 en vuelo. El
    // cliente 2 debe seguir avanzando aunque el 1 no complete.
    Request out;
    CHECK(s.pick(0, 1, out) && out.client_id == 1); // el primero, prioridad alta
    // El cliente 1 ya está en su cuota (1 en vuelo, sin completar). Las
    // siguientes elecciones deben ser del cliente 2.
    int client2_served = 0;
    for (int i = 0; i < 8; ++i) {
        if (s.pick(0, 1, out)) {
            CHECK(out.client_id == 2);
            ++client2_served;
        }
    }
    CHECK(client2_served == 8);
    std::printf("  cliente 1 atascado en cuota, cliente 2 sirvio %d\n", client2_served);

    // Cuando el cliente 1 completa, vuelve a ser elegible.
    s.complete(1);
    CHECK(s.pick(0, 1, out) && out.client_id == 1);
}

void test_deadline_tiebreak()
{
    section("desempate por plazo mas cercano");

    Scheduler s(16);
    s.set_client_quota(1, 16);
    // Misma prioridad y misma llegada; distinto plazo.
    s.submit(make(1, 5, 1, 1, 0, 500 * kMs));
    s.submit(make(2, 5, 1, 1, 0, 200 * kMs)); // plazo más cercano
    s.submit(make(3, 5, 1, 1, 0, 0));         // sin plazo

    Request out;
    CHECK(s.pick(0, 1, out) && out.id == 2); // plazo 200
    CHECK(s.pick(0, 1, out) && out.id == 1); // plazo 500
    CHECK(s.pick(0, 1, out) && out.id == 3); // sin plazo, el último
}

void test_deadline_miss_counted()
{
    section("los plazos incumplidos se cuentan");
    Scheduler s(16);
    s.set_client_quota(1, 16);
    s.submit(make(1, 5, 1, 1, 0, 100 * kMs));
    Request out;
    CHECK(s.pick(150 * kMs, 1, out)); // planificada 50 ms tarde
    CHECK(s.stats().deadline_missed == 1);
}

void test_model_grouping()
{
    section("preferencia suave por el modelo activo");

    Scheduler s(16);
    s.set_client_quota(1, 16);
    // Dos solicitudes de igual prioridad y llegada, distinto modelo.
    s.submit(make(1, 5, 1, 7, 0));  // modelo 7
    s.submit(make(2, 5, 1, 3, 0));  // modelo 3

    Request out;
    // Con el modelo 3 activo, gana la del modelo 3 pese al empate en prioridad.
    CHECK(s.pick(0, 3, out) && out.id == 2);
    // El bonus de modelo no debe superar a una diferencia de prioridad: una
    // solicitud de otro modelo pero mayor prioridad gana igual.
    Scheduler s2(16);
    s2.set_client_quota(1, 16);
    s2.submit(make(10, 5, 1, 7, 0)); // modelo activo, prioridad 5
    s2.submit(make(11, 6, 1, 3, 0)); // otro modelo, prioridad 6
    CHECK(s2.pick(0, 7, out) && out.id == 11); // manda la prioridad
}

void test_queue_full_and_cancel()
{
    section("cola llena y cancelacion");

    Scheduler s(4);
    s.set_client_quota(1, 16);
    CHECK(s.submit(make(1, 5, 1, 1, 0)));
    CHECK(s.submit(make(2, 5, 1, 1, 0)));
    CHECK(s.submit(make(3, 5, 1, 1, 0)));
    CHECK(s.submit(make(4, 5, 1, 1, 0)));
    CHECK(!s.submit(make(5, 5, 1, 1, 0))); // llena
    CHECK(s.stats().rejected_full == 1);

    CHECK(s.cancel(2)); // hueco libre
    CHECK(!s.cancel(2)); // ya no está
    CHECK(s.submit(make(5, 5, 1, 1, 0))); // ahora cabe
    CHECK(s.pending() == 4);
}

void test_determinism()
{
    section("mismo conjunto, misma decision sin importar el orden de insercion");

    auto run = [](const std::vector<Request> &requests) {
        Scheduler s(32);
        s.set_client_quota(1, 32);
        s.set_client_quota(2, 32);
        for (const Request &r : requests) {
            s.submit(r);
        }
        std::vector<uint64_t> order;
        Request out;
        while (s.pick(1000 * kMs, 1, out)) {
            order.push_back(out.id);
        }
        return order;
    };

    std::vector<Request> a = {
        make(1, 5, 1, 1, 100 * kMs), make(2, 9, 2, 1, 50 * kMs), make(3, 5, 1, 1, 80 * kMs),
        make(4, 3, 2, 1, 10 * kMs), make(5, 9, 1, 1, 60 * kMs),
    };
    std::vector<Request> b(a.rbegin(), a.rend()); // orden inverso

    const std::vector<uint64_t> order_a = run(a);
    const std::vector<uint64_t> order_b = run(b);
    CHECK(order_a == order_b);
    CHECK(order_a.size() == 5);
}

void test_no_allocation()
{
    section("sin asignaciones en regimen");

    Scheduler s(256);
    s.set_client_quota(1, 1000);

    // Calentamiento.
    for (uint64_t i = 0; i < 100; ++i) {
        s.submit(make(i, static_cast<uint8_t>(i % 8), 1, 1, i * kMs));
    }
    Request out;
    while (s.pick(1000 * kMs, 1, out)) {
        s.complete(out.client_id);
    }

    const p5hrt::ResourceUsage before = p5hrt::sample_resource_usage();
    for (uint64_t round = 0; round < 100000; ++round) {
        s.submit(make(round, static_cast<uint8_t>(round % 8), 1, 1, round * kMs));
        if (s.pick(round * kMs, 1, out)) {
            s.complete(out.client_id);
        }
    }
    const p5hrt::ResourceUsage delta = p5hrt::sample_resource_usage() - before;
    std::printf("  delta heap=%lld bytes tras 100000 ciclos submit/pick/complete\n",
                static_cast<long long>(delta.heap_bytes));
    CHECK(delta.heap_bytes == 0);
}

} // namespace

int main()
{
    test_priority_effect();
    test_fifo_within_priority();
    test_anti_starvation();
    test_client_quota_isolation();
    test_deadline_tiebreak();
    test_deadline_miss_counted();
    test_model_grouping();
    test_queue_full_and_cancel();
    test_determinism();
    test_no_allocation();

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
