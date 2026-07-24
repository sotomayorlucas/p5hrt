// Pruebas del registro de eventos persistente.
//
// Comprueban el anillo en disco: ida y vuelta, sobrescritura circular al
// llenarse, supervivencia a "reinicios" (reabrir el mismo fichero) y el seqlock
// por registro bajo un escritor y un lector concurrentes. La integridad bajo
// concurrencia se valida con campos derivados de un contador: cualquier lectura
// rota rompería la relación, así que ThreadSanitizer y la aserción la cazan.

#include "p5hrt/persist/event_log.hpp"

#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <string>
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
using namespace p5hrt::persist;

namespace fs = std::filesystem;

std::string temp_path(const char *tag)
{
    fs::path p = fs::temp_directory_path();
    p /= std::string("p5hrt-eventlog-") + tag + "-" + std::to_string(::getpid()) + ".bin";
    return p.string();
}

// Rellena un registro de forma determinista a partir de un contador, para poder
// verificar su integridad después. Con un solo escritor sobre un fichero nuevo,
// el contador coincide con la seq que asignará append.
EventRecord make_record(uint64_t counter)
{
    EventRecord r;
    r.wall_ns = counter;
    r.mono_ns = counter * 3;
    r.state = static_cast<uint32_t>(counter % 8);
    r.prev_state = static_cast<uint32_t>((counter + 7) % 8);
    r.confidence = static_cast<float>(counter % 100) / 100.0F;
    r.flags = kFlagHeartbeat;
    for (uint32_t i = 0; i < kSnapshotFeatures; ++i) {
        r.snapshot[i] = static_cast<uint8_t>((counter + i) & 0xFF);
    }
    return r;
}

// Comprueba que un registro cumple la relación de make_record para su wall_ns.
bool consistent(const EventRecord &r)
{
    if (r.mono_ns != r.wall_ns * 3) {
        return false;
    }
    if (r.state != r.wall_ns % 8 || r.prev_state != (r.wall_ns + 7) % 8) {
        return false;
    }
    for (uint32_t i = 0; i < kSnapshotFeatures; ++i) {
        if (r.snapshot[i] != static_cast<uint8_t>((r.wall_ns + i) & 0xFF)) {
            return false;
        }
    }
    return true;
}

void test_round_trip()
{
    section("ida y vuelta: se leen los eventos escritos, en orden");
    const std::string path = temp_path("rt");
    fs::remove(path);
    std::string error;
    auto log = EventLog::open(path, 1024, error);
    CHECK(log != nullptr);
    if (!log) {
        std::printf("  %s\n", error.c_str());
        return;
    }

    constexpr uint64_t n = 500;
    for (uint64_t i = 1; i <= n; ++i) {
        log->append(make_record(i));
    }
    CHECK(log->total_appended() == n);

    std::vector<EventRecord> out(2048);
    const size_t got = log->read_recent(out.data(), out.size());
    CHECK(got == n);
    bool ordered = true, ok = true;
    for (size_t i = 0; i < got; ++i) {
        if (out[i].seq != i + 1) {
            ordered = false;
        }
        if (!consistent(out[i])) {
            ok = false;
        }
    }
    CHECK(ordered);
    CHECK(ok);
    fs::remove(path);
}

void test_wraparound()
{
    section("circular: al llenarse conserva los más recientes, secuencia intacta");
    const std::string path = temp_path("wrap");
    fs::remove(path);
    std::string error;
    auto log = EventLog::open(path, 256, error); // capacidad potencia de dos
    CHECK(log != nullptr);
    if (!log) {
        return;
    }
    const uint64_t cap = log->capacity();
    CHECK(cap == 256);

    const uint64_t n = cap * 4 + 37; // muchas vueltas
    for (uint64_t i = 1; i <= n; ++i) {
        log->append(make_record(i));
    }
    CHECK(log->total_appended() == n);

    std::vector<EventRecord> out(cap);
    const size_t got = log->read_recent(out.data(), out.size());
    CHECK(got == cap); // el anillo lleno devuelve exactamente capacidad
    // El más antiguo devuelto es n-cap+1; el más nuevo es n.
    CHECK(out[0].seq == n - cap + 1);
    CHECK(out[got - 1].seq == n);
    bool ok = true;
    for (size_t i = 0; i < got; ++i) {
        if (!consistent(out[i]) || out[i].seq != n - cap + 1 + i) {
            ok = false;
        }
    }
    CHECK(ok);
    fs::remove(path);
}

void test_max_limit()
{
    section("lectura: max acota a los más recientes");
    const std::string path = temp_path("max");
    fs::remove(path);
    std::string error;
    auto log = EventLog::open(path, 1024, error);
    CHECK(log != nullptr);
    if (!log) {
        return;
    }
    for (uint64_t i = 1; i <= 800; ++i) {
        log->append(make_record(i));
    }
    std::vector<EventRecord> out(10);
    const size_t got = log->read_recent(out.data(), out.size());
    CHECK(got == 10);
    CHECK(out[0].seq == 791); // 800-10+1
    CHECK(out[9].seq == 800);
    fs::remove(path);
}

void test_persist_across_reopen()
{
    section("reinicio: reabrir el mismo fichero conserva la historia");
    const std::string path = temp_path("persist");
    fs::remove(path);
    std::string error;
    {
        auto log = EventLog::open(path, 512, error);
        CHECK(log != nullptr);
        if (!log) {
            return;
        }
        for (uint64_t i = 1; i <= 300; ++i) {
            log->append(make_record(i));
        }
        log->flush_async();
    } // se cierra: simula el fin del proceso

    auto log = EventLog::open(path, 512, error); // "arranque tras reiniciar"
    CHECK(log != nullptr);
    if (!log) {
        return;
    }
    CHECK(log->total_appended() == 300); // la historia sobrevivió
    // Se puede seguir añadiendo desde donde iba: la seq continúa.
    log->append(make_record(301));
    CHECK(log->total_appended() == 301);
    std::vector<EventRecord> out(512);
    const size_t got = log->read_recent(out.data(), out.size());
    CHECK(got == 301);
    CHECK(out[got - 1].seq == 301);
    fs::remove(path);
}

void test_reinit_on_incompatible()
{
    section("incompatible: distinta capacidad reinicia el fichero");
    const std::string path = temp_path("reinit");
    fs::remove(path);
    std::string error;
    {
        auto log = EventLog::open(path, 256, error);
        CHECK(log != nullptr);
        if (log) {
            for (uint64_t i = 1; i <= 100; ++i) {
                log->append(make_record(i));
            }
        }
    }
    // Reabrir con otra capacidad: no se puede reusar, se reinicia a cero.
    auto log = EventLog::open(path, 1024, error);
    CHECK(log != nullptr);
    if (!log) {
        return;
    }
    CHECK(log->capacity() == 1024);
    CHECK(log->total_appended() == 0);
    fs::remove(path);
}

// Escritor y lector concurrentes: el escritor añade a toda velocidad forzando
// muchas vueltas; el lector lee sin parar y comprueba que ningún registro
// entregado está roto y que cada lote sale ordenado. El seqlock debe garantizar
// que una sobrescritura a medias nunca se entrega.
void test_concurrent_reader()
{
    section("concurrencia: seqlock, sin lecturas rotas bajo escritor rápido");
    const std::string path = temp_path("concurrent");
    fs::remove(path);
    std::string error;
    auto log = EventLog::open(path, 1024, error);
    CHECK(log != nullptr);
    if (!log) {
        return;
    }
    const uint64_t cap = log->capacity();
    // El lector deja holgura (un cuarto del anillo), como las ventanas
    // deslizantes: así el escritor puede avanzar durante la copia sin invalidar
    // el lote, y la validación entrega datos en vez de rechazar siempre.
    const size_t batch = static_cast<size_t>(cap / 4);

    constexpr uint64_t total = 300000;
    std::atomic<bool> done{false};
    std::atomic<uint64_t> torn{0};
    std::atomic<uint64_t> disorder{0};
    std::atomic<uint64_t> nonempty{0};
    std::atomic<uint64_t> reads{0};

    std::thread reader([&] {
        std::vector<EventRecord> out(batch);
        while (!done.load(std::memory_order_acquire)) {
            const size_t got = log->read_recent(out.data(), out.size());
            if (got > 0) {
                nonempty.fetch_add(1, std::memory_order_relaxed);
            }
            uint64_t last = 0;
            for (size_t i = 0; i < got; ++i) {
                if (!consistent(out[i])) {
                    torn.fetch_add(1, std::memory_order_relaxed);
                }
                if (out[i].seq <= last) {
                    disorder.fetch_add(1, std::memory_order_relaxed);
                }
                last = out[i].seq;
            }
            reads.fetch_add(1, std::memory_order_relaxed);
        }
    });

    for (uint64_t i = 1; i <= total; ++i) {
        log->append(make_record(i));
    }
    done.store(true, std::memory_order_release);
    reader.join();

    std::printf("  lecturas=%llu  con_datos=%llu  rotas=%llu  desordenadas=%llu\n",
                static_cast<unsigned long long>(reads.load()),
                static_cast<unsigned long long>(nonempty.load()),
                static_cast<unsigned long long>(torn.load()),
                static_cast<unsigned long long>(disorder.load()));
    CHECK(torn.load() == 0);      // ninguna lectura rota se entregó
    CHECK(disorder.load() == 0);  // cada lote salió ordenado
    CHECK(reads.load() > 0);      // el lector llegó a correr
    CHECK(nonempty.load() > 0);   // y llegó a leer lotes válidos (no solo rechazos)
    CHECK(log->total_appended() == total);
    fs::remove(path);
}

} // namespace

int main()
{
    test_round_trip();
    test_wraparound();
    test_max_limit();
    test_persist_across_reopen();
    test_reinit_on_incompatible();
    test_concurrent_reader();

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
