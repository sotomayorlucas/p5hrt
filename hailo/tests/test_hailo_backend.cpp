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
#include <unordered_map>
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

    // Pool de slots libres del cliente: cada solicitud lleva como token el slot
    // -y por tanto la arena- donde esta su tensor. Al completar, el slot vuelve
    // al pool. Asi hay varios trabajos en vuelo a la vez, uno por slot.
    std::vector<uint32_t> free_slots;
    for (uint32_t slot = 0; slot < 4; ++slot) {
        free_slots.push_back(slot);
    }
    std::unordered_map<uint64_t, uint32_t> request_slot;

    uint64_t completed = 0;
    dispatcher.on_result([&](const TraceRecord &r) {
        ++completed;
        CHECK(r.ok());
        CHECK(r.inference_ns() > 0); // la inferencia real tardó algo
        auto it = request_slot.find(r.request_id);
        if (it != request_slot.end()) {
            free_slots.push_back(it->second);
            request_slot.erase(it);
        }
    });

    constexpr uint64_t kTotal = 200;
    uint64_t id = 1;
    uint64_t submitted = 0;
    const uint64_t deadline = monotonic_ns() + 30'000'000'000ULL; // 30 s de guarda
    while (completed < kTotal && monotonic_ns() < deadline) {
        while (!free_slots.empty() && submitted < kTotal) {
            const uint32_t slot = free_slots.back();
            engine::Submission s;
            s.request_id = id;
            s.client_id = 1;
            s.model_id = kModel;
            s.priority = 5;
            s.capture_ns = monotonic_ns();
            s.enqueue_ns = s.capture_ns;
            s.token = slot; // el slot de la arena de este trabajo
            if (!dispatcher.submit(s)) {
                break;
            }
            free_slots.pop_back();
            request_slot[id] = slot;
            ++id;
            ++submitted;
        }
        const engine::Engine::StepResult step = dispatcher.step(monotonic_ns());
        if (step.launched == 0 && step.completed == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }

    std::printf("  completadas %llu de %llu (hasta 4 en vuelo por slot)\n",
                static_cast<unsigned long long>(completed), static_cast<unsigned long long>(kTotal));
    CHECK(completed == kTotal);
    CHECK(backend->in_flight() == 0);

    const MetricsEntry *m1 = dispatcher.metrics().find(1, kModel);
    CHECK(m1 != nullptr && m1->completed == kTotal);
    if (m1 != nullptr) {
        std::printf("  inferencia p50=%llu us, e2e p50=%llu us\n",
                    static_cast<unsigned long long>(m1->inference.percentile_ns(0.5) / 1000),
                    static_cast<unsigned long long>(m1->total.percentile_ns(0.5) / 1000));
    }

    TraceRecord t;
    CHECK(dispatcher.traces().total_recorded() > 0);

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
