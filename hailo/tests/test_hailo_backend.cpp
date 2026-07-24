// Prueba on-device: el despachador con el backend HailoRT real.
//
// Corre el modelo de telemetría de verdad a través del Engine, sin daemon ni
// clientes: solicitudes sintéticas directas al despachador. Valida que el Engine
// conduce inferencia real correctamente -todas completan, con trazas y métricas
// coherentes- antes de montar encima el daemon multicliente.
//
// Necesita el Hailo y el HEF de telemetría; si no están, se salta con éxito para
// no romper una compilación sin dispositivo.

#include "p5hrt/clock.hpp"
#include "p5hrt/engine/engine.hpp"
#include "p5hrt/hailo_backend.hpp"
#include "p5hrt/hef_session.hpp"

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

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

using namespace p5hrt;

const char *kHef = "models/telemetry/telemetry.hef";

} // namespace

int main()
{
    std::printf("== despachador con backend HailoRT real (%s)\n", kHef);

    SessionOptions options;
    options.hef_path = kHef;
    options.slots = 4;
    std::string error;
    std::unique_ptr<HefSession> session = HefSession::create(options, error);
    if (!session) {
        std::printf("  (sin dispositivo o sin HEF: %s) -- prueba omitida\n", error.c_str());
        return 0; // no es un fallo: permite compilar y testear sin Hailo
    }
    session->prepare_buffers(0x5EED);

    const uint32_t kModel = 1;
    auto backend = std::make_unique<HailoBackend>(kModel, std::move(session));
    CHECK(backend->capacity() == 4);
    CHECK(backend->in_flight() == 0);

    engine::Engine::Config cfg;
    cfg.queue_capacity = 128;
    engine::Engine dispatcher(cfg);
    dispatcher.add_backend(backend.get());
    dispatcher.set_client_quota(1, 8);
    dispatcher.set_client_quota(2, 8);

    uint64_t completed = 0;
    dispatcher.on_result([&](const TraceRecord &r) {
        ++completed;
        CHECK(r.ok());
        CHECK(r.inference_ns() > 0); // la inferencia real tardó algo
    });

    // Dos clientes envían al mismo modelo, 100 solicitudes cada uno.
    constexpr uint64_t kPerClient = 100;
    uint64_t id = 1;
    for (uint64_t i = 0; i < kPerClient; ++i) {
        engine::Submission s;
        s.request_id = id++;
        s.client_id = 1;
        s.model_id = kModel;
        s.priority = 5;
        s.capture_ns = monotonic_ns();
        s.enqueue_ns = s.capture_ns;
        while (!dispatcher.submit(s)) {
            // Cola llena: dar un paso para hacer sitio.
            dispatcher.step(monotonic_ns());
        }
        engine::Submission s2 = s;
        s2.request_id = id++;
        s2.client_id = 2;
        s2.capture_ns = monotonic_ns();
        s2.enqueue_ns = s2.capture_ns;
        while (!dispatcher.submit(s2)) {
            dispatcher.step(monotonic_ns());
        }
    }

    // Bucle de despacho hasta drenar, como haría el daemon.
    const uint64_t deadline = monotonic_ns() + 30'000'000'000ULL; // 30 s de guarda
    while (completed < kPerClient * 2 && monotonic_ns() < deadline) {
        const engine::Engine::StepResult step = dispatcher.step(monotonic_ns());
        if (step.launched == 0 && step.completed == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }

    std::printf("  completadas %llu de %llu\n", static_cast<unsigned long long>(completed),
                static_cast<unsigned long long>(kPerClient * 2));
    CHECK(completed == kPerClient * 2);
    CHECK(backend->in_flight() == 0);

    // Métricas por cliente.
    const MetricsEntry *m1 = dispatcher.metrics().find(1, kModel);
    const MetricsEntry *m2 = dispatcher.metrics().find(2, kModel);
    CHECK(m1 != nullptr && m1->completed == kPerClient);
    CHECK(m2 != nullptr && m2->completed == kPerClient);
    if (m1 != nullptr) {
        std::printf("  cliente1: %llu completadas, inferencia p50=%llu us, e2e p50=%llu us\n",
                    static_cast<unsigned long long>(m1->completed),
                    static_cast<unsigned long long>(m1->inference.percentile_ns(0.5) / 1000),
                    static_cast<unsigned long long>(m1->total.percentile_ns(0.5) / 1000));
    }

    // Una traza concreta es seguible.
    TraceRecord t;
    CHECK(dispatcher.traces().find(kPerClient * 2, t) || dispatcher.traces().total_recorded() > 0);

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
