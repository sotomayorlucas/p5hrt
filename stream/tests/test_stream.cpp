// Pruebas del plano de ingesta: historia de muestras y construccion de ventanas.
//
// La prueba que importa es la de lectura rota: un productor rapido sobrescribe
// mientras el consumidor copia ventanas, y se verifica que ninguna ventana
// aceptada por la validacion contiene datos mezclados de dos momentos. Un fallo
// aqui alimentaria basura al modelo sin que nada se queje.

#include "p5hrt/clock.hpp"
#include "p5hrt/resource_usage.hpp"
#include "p5hrt/stream/sample_history.hpp"
#include "p5hrt/stream/window.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <thread>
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
using namespace p5hrt::stream;

// Valor de feature que codifica el numero de secuencia. float32 representa
// enteros exactos hasta 2^24; se acota la secuencia por debajo para que la
// comparacion sea exacta y una lectura rota se detecte sin ambiguedad.
constexpr uint64_t kSeqModulo = 1u << 20;
float encode(uint64_t seq) { return static_cast<float>(seq % kSeqModulo); }

void test_basic()
{
    section("historia: append y snapshot de un hilo");

    SampleHistory history(4, 16);
    CHECK(history.feature_count() == 4);
    CHECK(history.capacity() == 16); // ya es potencia de dos

    float out[4 * 8];
    uint64_t ts[8];
    // Sin muestras suficientes todavia.
    CHECK(!history.snapshot_last(8, out, ts));

    for (uint64_t s = 0; s < 10; ++s) {
        const float feat[4] = {encode(s), encode(s), encode(s), encode(s)};
        history.append(1000 + s, feat);
    }
    CHECK(history.total_appended() == 10);

    CHECK(history.snapshot_last(8, out, ts));
    // Las ultimas 8 de 10 son las muestras 2..9.
    for (uint32_t i = 0; i < 8; ++i) {
        CHECK(ts[i] == 1000 + 2 + i);
        for (uint32_t f = 0; f < 4; ++f) {
            CHECK(out[i * 4 + f] == encode(2 + i));
        }
    }

    // count mayor que la capacidad se rechaza.
    float big[4 * 32];
    uint64_t bigts[32];
    CHECK(!history.snapshot_last(32, big, bigts));
}

void test_capacity_rounding()
{
    section("historia: capacidad redondeada a potencia de dos");
    SampleHistory a(2, 100);
    CHECK(a.capacity() == 128);
    SampleHistory b(2, 64);
    CHECK(b.capacity() == 64);
    SampleHistory c(2, 3);
    CHECK(c.capacity() == 4);
}

void test_torn_read_stress()
{
    section("historia: sin lecturas rotas bajo productor rapido");

    constexpr uint32_t kFeatures = 8;
    constexpr uint32_t kCapacity = 256;
    constexpr uint32_t kWindow = 32;
    constexpr uint64_t kTotal = 5000000;

    SampleHistory history(kFeatures, kCapacity);

    std::atomic<bool> producer_done{false};
    std::atomic<uint64_t> accepted{0};
    std::atomic<uint64_t> rejected{0};
    std::atomic<uint64_t> inconsistent{0};

    std::thread consumer([&] {
        std::vector<float> out(static_cast<size_t>(kWindow) * kFeatures);
        std::vector<uint64_t> ts(kWindow);
        while (!producer_done.load(std::memory_order_acquire)) {
            if (!history.snapshot_last(kWindow, out.data(), ts.data())) {
                rejected.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            accepted.fetch_add(1, std::memory_order_relaxed);
            // Consistencia: timestamps consecutivos, y todas las features de una
            // muestra iguales entre si y al valor que codifica su timestamp.
            bool ok = true;
            for (uint32_t i = 0; i < kWindow; ++i) {
                if (i > 0 && ts[i] != ts[i - 1] + 1) {
                    ok = false;
                    break;
                }
                const float expected = encode(ts[i]);
                for (uint32_t f = 0; f < kFeatures; ++f) {
                    if (out[i * kFeatures + f] != expected) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) {
                    break;
                }
            }
            if (!ok) {
                inconsistent.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });

    for (uint64_t s = 0; s < kTotal; ++s) {
        float feat[kFeatures];
        const float value = encode(s);
        for (uint32_t f = 0; f < kFeatures; ++f) {
            feat[f] = value;
        }
        history.append(s, feat);
    }
    producer_done.store(true, std::memory_order_release);
    consumer.join();

    std::printf("  aceptadas=%llu  rechazadas=%llu  inconsistentes=%llu\n",
                static_cast<unsigned long long>(accepted.load()),
                static_cast<unsigned long long>(rejected.load()),
                static_cast<unsigned long long>(inconsistent.load()));

    // Lo esencial: ninguna ventana aceptada fue inconsistente. Las rechazadas
    // son correctas (el productor lapo la ventana y se descarto).
    CHECK(inconsistent.load() == 0);
    CHECK(accepted.load() > 0); // el consumidor consiguio ventanas validas
}

void test_windower_tumbling()
{
    section("ventanas no superpuestas (stride == count)");

    SampleHistory history(2, 64);
    WindowSpec spec;
    spec.count = 8;
    spec.stride = 8;
    Windower windower(history, spec);

    WindowResult result;
    CHECK(!windower.try_build(result)); // sin muestras

    // 8 muestras: una ventana.
    for (uint64_t s = 0; s < 8; ++s) {
        const float feat[2] = {encode(s), encode(s)};
        history.append(s, feat);
    }
    CHECK(windower.try_build(result));
    CHECK(result.window_index == 0);
    CHECK(result.oldest_sample_ns == 0);
    CHECK(result.newest_sample_ns == 7);
    CHECK(!windower.try_build(result)); // no hay muestras nuevas suficientes

    // 8 mas: segunda ventana, sin solaparse con la primera.
    for (uint64_t s = 8; s < 16; ++s) {
        const float feat[2] = {encode(s), encode(s)};
        history.append(s, feat);
    }
    CHECK(windower.try_build(result));
    CHECK(result.window_index == 1);
    CHECK(result.oldest_sample_ns == 8);
    CHECK(result.newest_sample_ns == 15);
    CHECK(windower.windows_emitted() == 2);
    CHECK(windower.windows_skipped() == 0);
}

void test_windower_sliding()
{
    section("ventanas deslizantes (stride < count)");

    SampleHistory history(1, 64);
    WindowSpec spec;
    spec.count = 8;
    spec.stride = 2;
    Windower windower(history, spec);

    for (uint64_t s = 0; s < 8; ++s) {
        const float feat = encode(s);
        history.append(s, &feat);
    }
    WindowResult result;
    CHECK(windower.try_build(result));
    CHECK(result.newest_sample_ns == 7);

    // Con 2 muestras nuevas, otra ventana que se solapa con la anterior.
    for (uint64_t s = 8; s < 10; ++s) {
        const float feat = encode(s);
        history.append(s, &feat);
    }
    CHECK(windower.try_build(result));
    CHECK(result.oldest_sample_ns == 2);
    CHECK(result.newest_sample_ns == 9);
}

void test_windower_skip_under_overload()
{
    section("ventanas: descarta intermedias si el consumidor se retrasa");

    SampleHistory history(1, 1024);
    WindowSpec spec;
    spec.count = 8;
    spec.stride = 4;
    Windower windower(history, spec);

    // Llegan de golpe muchas muestras sin que el consumidor construya ventanas:
    // 8 + 4*10 = 48 muestras -> deberian corresponder a 11 limites de stride.
    for (uint64_t s = 0; s < 48; ++s) {
        const float feat = encode(s);
        history.append(s, &feat);
    }
    WindowResult result;
    CHECK(windower.try_build(result));
    // Una sola ventana emitida, con las muestras mas frescas; el resto,
    // descartadas.
    CHECK(result.newest_sample_ns == 47);
    CHECK(windower.windows_emitted() == 1);
    CHECK(windower.windows_skipped() == 10);
    // No hay mas ventanas hasta que lleguen stride muestras nuevas.
    CHECK(!windower.try_build(result));
}

void test_no_allocation()
{
    section("ventanas: sin asignaciones en regimen");

    SampleHistory history(8, 512);
    WindowSpec spec;
    spec.count = 32;
    spec.stride = 1;
    Windower windower(history, spec);

    // Calentamiento.
    for (uint64_t s = 0; s < 64; ++s) {
        float feat[8];
        for (uint32_t f = 0; f < 8; ++f) {
            feat[f] = encode(s);
        }
        history.append(s, feat);
    }
    WindowResult result;
    windower.try_build(result);

    const ResourceUsage before = sample_resource_usage();
    for (uint64_t s = 64; s < 100064; ++s) {
        float feat[8];
        for (uint32_t f = 0; f < 8; ++f) {
            feat[f] = encode(s);
        }
        history.append(s, feat);
        windower.try_build(result);
    }
    const ResourceUsage delta = sample_resource_usage() - before;
    std::printf("  delta heap=%lld bytes tras 100000 muestras y ventanas\n",
                static_cast<long long>(delta.heap_bytes));
    CHECK(delta.heap_bytes == 0);
}

} // namespace

int main()
{
    test_basic();
    test_capacity_rounding();
    test_torn_read_stress();
    test_windower_tumbling();
    test_windower_sliding();
    test_windower_skip_under_overload();
    test_no_allocation();

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
