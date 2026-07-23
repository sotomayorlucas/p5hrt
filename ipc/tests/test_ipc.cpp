// Pruebas del plano de datos y del plano de control.
//
// No necesitan Hailo, asi que pueden ejecutarse en cualquier momento y son la
// primera linea de defensa contra un fallo de concurrencia, que en el daemon
// se manifestaria como un cuelgue esporadico imposible de atribuir.
//
// El protocolo de espera se validó reproduciendo su fallo de forma
// determinista: con la version incorrecta (flag seq_cst sin fence) test_wait_
// protocol falla en las ocho de ocho ejecuciones; con los fences, cero de doce
// a volumen completo. ThreadSanitizer pasa pero NO valida esa parte: avisa de
// que no sabe modelar atomic_thread_fence. La prueba de aqui es la autoridad,
// no TSan.

#include "p5hrt/clock.hpp"
#include "p5hrt/ipc/layout.hpp"
#include "p5hrt/ipc/notifier.hpp"
#include "p5hrt/ipc/protocol.hpp"
#include "p5hrt/ipc/ring.hpp"
#include "p5hrt/ipc/session_view.hpp"
#include "p5hrt/ipc/shared_segment.hpp"

#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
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

void section(const char *name)
{
    std::printf("\n== %s\n", name);
}

using namespace p5hrt;
using namespace p5hrt::ipc;

void test_layout()
{
    section("disposicion del segmento");

    SegmentLayout layout{};
    CHECK(compute_layout(4, 8, 1000, 200, layout));
    CHECK(layout.magic == kSegmentMagic);
    CHECK(layout.slot_count == 4);
    CHECK(validate_layout(layout, layout.total_bytes));

    // Las arenas empiezan en pagina y no se solapan.
    const uint64_t page = page_aligned_stride(1);
    CHECK(layout.input_arena_offset % page == 0);
    CHECK(layout.output_arena_offset % page == 0);
    CHECK(layout.input_arena_offset + page_aligned_stride(1000) * 4 <= layout.output_arena_offset);
    CHECK(layout.output_arena_offset + page_aligned_stride(200) * 4 <= layout.total_bytes);

    // Parametros invalidos.
    SegmentLayout rejected{};
    CHECK(!compute_layout(0, 8, 1000, 200, rejected));
    CHECK(!compute_layout(4, 6, 1000, 200, rejected));  // capacidad no potencia de dos
    CHECK(!compute_layout(8, 4, 1000, 200, rejected));  // capacidad menor que los slots
    CHECK(!compute_layout(4, 8, 0, 200, rejected));

    // Una cabecera manipulada no debe superar la validacion. Es el caso que
    // importa: la cabecera la escribe otro proceso.
    SegmentLayout tampered = layout;
    tampered.input_arena_offset += 64;
    CHECK(!validate_layout(tampered, tampered.total_bytes));

    tampered = layout;
    tampered.magic = 0xDEADBEEF;
    CHECK(!validate_layout(tampered, tampered.total_bytes));

    tampered = layout;
    tampered.slot_count = 1u << 30;
    CHECK(!validate_layout(tampered, layout.total_bytes));

    // Un segmento mas pequeno de lo que la cabecera declara.
    CHECK(!validate_layout(layout, layout.total_bytes - 1));
}

void test_ring_basics()
{
    section("anillo SPSC, un solo hilo");

    constexpr uint32_t kCapacity = 4;
    std::vector<uint8_t> memory(SubmitRing::bytes_for(kCapacity));
    SubmitRing ring(memory.data(), kCapacity);
    ring.initialize();

    SubmitEntry entry{};
    CHECK(ring.empty());
    CHECK(ring.size() == 0);
    CHECK(!ring.pop(entry));

    for (uint32_t i = 0; i < kCapacity; ++i) {
        CHECK(ring.push(SubmitEntry{i, i, i}));
    }
    CHECK(ring.size() == kCapacity);
    CHECK(!ring.empty());

    // Lleno: el envio se rechaza y se contabiliza el desborde.
    CHECK(!ring.push(SubmitEntry{99, 99, 99}));
    CHECK(ring.overflow_count() == 1);

    for (uint32_t i = 0; i < kCapacity; ++i) {
        CHECK(ring.pop(entry));
        CHECK(entry.slot == i);
        CHECK(entry.sequence == i);
    }
    CHECK(ring.empty());
    CHECK(!ring.pop(entry));

    // Vuelta al principio del buffer varias veces.
    for (uint32_t round = 0; round < 100; ++round) {
        CHECK(ring.push(SubmitEntry{round, round, round}));
        CHECK(ring.pop(entry));
        CHECK(entry.slot == round);
    }
}

void test_ring_index_wraparound()
{
    section("anillo SPSC, vuelta del contador de 32 bits");

    // Los indices crecen sin limite y se enmascaran. Cuando desbordan 2^32 la
    // resta sigue dando la ocupacion correcta por aritmetica modular. Es un
    // caso que en produccion tardaria dias en aparecer y semanas en
    // diagnosticarse, asi que se fuerza aqui.
    constexpr uint32_t kCapacity = 8;
    std::vector<uint8_t> memory(SubmitRing::bytes_for(kCapacity));
    SubmitRing ring(memory.data(), kCapacity);
    ring.initialize();

    auto *header = reinterpret_cast<RingHeader *>(memory.data());
    const uint32_t near_overflow = 0xFFFFFFFCU;
    header->head.store(near_overflow, std::memory_order_relaxed);
    header->tail.store(near_overflow, std::memory_order_relaxed);

    CHECK(ring.empty());
    CHECK(ring.size() == 0);

    SubmitEntry entry{};
    for (uint32_t i = 0; i < 16; ++i) {
        CHECK(ring.push(SubmitEntry{i, i, i}));
        CHECK(ring.size() == 1);
        CHECK(ring.pop(entry));
        CHECK(entry.slot == i);
        CHECK(ring.empty());
    }

    // Y tambien llenandolo por encima del punto de vuelta.
    header->head.store(near_overflow, std::memory_order_relaxed);
    header->tail.store(near_overflow, std::memory_order_relaxed);
    for (uint32_t i = 0; i < kCapacity; ++i) {
        CHECK(ring.push(SubmitEntry{i, i, i}));
    }
    CHECK(ring.size() == kCapacity);
    CHECK(!ring.push(SubmitEntry{0, 0, 0}));
    for (uint32_t i = 0; i < kCapacity; ++i) {
        CHECK(ring.pop(entry));
        CHECK(entry.slot == i);
    }
    CHECK(ring.empty());
}

// Volumen del test concurrente. Bajo sanitizer, 2 M mensajes tardan minutos;
// P5HRT_TEST_MESSAGES permite bajarlo sin recompilar.
uint32_t concurrent_message_count()
{
    if (const char *env = std::getenv("P5HRT_TEST_MESSAGES")) {
        const long value = std::strtol(env, nullptr, 10);
        if (value > 0) {
            return static_cast<uint32_t>(value);
        }
    }
    return 2000000;
}

void test_ring_concurrent()
{
    section("anillo SPSC, productor y consumidor concurrentes");

    constexpr uint32_t kCapacity = 64;
    const uint32_t kMessages = concurrent_message_count();
    std::vector<uint8_t> memory(SubmitRing::bytes_for(kCapacity));
    SubmitRing ring(memory.data(), kCapacity);
    ring.initialize();

    std::atomic<bool> producer_done{false};
    std::atomic<uint32_t> received{0};
    std::atomic<uint32_t> out_of_order{0};

    std::thread consumer([&] {
        SubmitEntry entry{};
        uint32_t expected = 0;
        while (expected < kMessages) {
            if (!ring.pop(entry)) {
                if (producer_done.load(std::memory_order_acquire) && ring.empty()) {
                    break;
                }
                std::this_thread::yield();
                continue;
            }
            // La integridad importa mas que el orden: cada entrada tiene que
            // llegar entera y en secuencia, sin mezclar campos de dos envios.
            if (entry.sequence != expected || entry.slot != expected % kCapacity ||
                entry.enqueue_ns != static_cast<uint64_t>(expected) * 3) {
                out_of_order.fetch_add(1, std::memory_order_relaxed);
            }
            ++expected;
            received.store(expected, std::memory_order_relaxed);
        }
    });

    for (uint32_t i = 0; i < kMessages; ++i) {
        SubmitEntry entry{i % kCapacity, i, static_cast<uint64_t>(i) * 3};
        while (!ring.push(entry)) {
            std::this_thread::yield();
        }
    }
    producer_done.store(true, std::memory_order_release);
    consumer.join();

    CHECK(received.load() == kMessages);
    CHECK(out_of_order.load() == 0);
    std::printf("  %u mensajes, %llu desbordes\n", received.load(),
                static_cast<unsigned long long>(ring.overflow_count()));
}

void test_wait_protocol()
{
    section("protocolo de espera sin despertares perdidos");

    // Condiciones adversas a proposito: cola de 2 para maximizar cuantas veces
    // el consumidor toca el fondo y tiene que dormirse, que es cuando el patron
    // StoreLoad se pone a prueba. Sin la correccion del fence, esto se cuelga en
    // una de cada pocas ejecuciones.
    constexpr uint32_t kCapacity = 2;
    constexpr uint32_t kMessages = 200000;
    std::vector<uint8_t> memory(SubmitRing::bytes_for(kCapacity));
    SubmitRing ring(memory.data(), kCapacity);
    ring.initialize();

    std::string error;
    Notifier notifier = Notifier::create(error);
    CHECK(notifier.valid());

    std::atomic<uint32_t> consumed{0};
    std::atomic<bool> lost_wakeup{false};

    std::thread consumer([&] {
        SubmitEntry entry{};
        uint32_t expected = 0;
        while (expected < kMessages) {
            if (ring.pop(entry)) {
                if (entry.sequence != expected) {
                    lost_wakeup.store(true, std::memory_order_relaxed);
                }
                ++expected;
                consumed.store(expected, std::memory_order_relaxed);
                continue;
            }
            ring.announce_waiting();
            if (!ring.empty()) {
                ring.cancel_waiting();
                continue;
            }
            // Plazo corto: si el protocolo pierde un despertar, el trabajo esta
            // encolado y este wait vence de inmediato. Se marca el fallo y se
            // drena a mano, para que la prueba termine en vez de colgarse y haya
            // que diagnosticar con gdb como paso la primera vez.
            if (!notifier.wait(200)) {
                if (!ring.empty()) {
                    lost_wakeup.store(true, std::memory_order_relaxed);
                }
            }
        }
    });

    for (uint32_t i = 0; i < kMessages; ++i) {
        SubmitEntry entry{i % kCapacity, i, i};
        while (!ring.push(entry)) {
            std::this_thread::yield();
        }
        if (ring.should_wake_consumer()) {
            notifier.signal();
        }
    }
    consumer.join();

    CHECK(!lost_wakeup.load());
    CHECK(consumed.load() == kMessages);
}

void test_notifier()
{
    section("despertador");

    std::string error;
    Notifier notifier = Notifier::create(error);
    CHECK(notifier.valid());

    // Sin senal previa, la espera vence.
    const uint64_t before = monotonic_ns();
    CHECK(!notifier.wait(50));
    CHECK(monotonic_ns() - before >= 40ULL * 1000000ULL);

    notifier.signal();
    CHECK(notifier.wait(1000));
    // Ya drenado por wait(): la siguiente espera debe vencer.
    CHECK(!notifier.wait(20));

    // Varias senales se acumulan y un solo drenaje las consume todas.
    notifier.signal();
    notifier.signal();
    notifier.signal();
    CHECK(notifier.wait(1000));
    CHECK(!notifier.wait(20));
}

void test_shared_segment()
{
    section("segmento compartido y sellos");

    std::string error;
    SegmentLayout layout{};
    CHECK(compute_layout(4, 8, 4096, 1024, layout));

    SharedSegment segment = SharedSegment::create(layout.total_bytes, "p5hrt-test", error);
    CHECK(segment.valid());
    CHECK(segment.size() == layout.total_bytes);

    // El sello de tamano tiene que impedir que nadie encoja el segmento bajo
    // los pies del daemon.
    CHECK(::ftruncate(segment.fd(), 4096) != 0);

    SessionView daemon_view;
    CHECK(daemon_view.initialize(segment.data(), segment.size(), layout, error));

    // Enganche desde el mismo proceso, que es lo que hara el cliente con el
    // descriptor recibido.
    SharedSegment attached = SharedSegment::attach(::dup(segment.fd()), layout.total_bytes, error);
    CHECK(attached.valid());

    SessionView client_view;
    CHECK(client_view.attach(attached.data(), attached.size(), error));
    CHECK(client_view.layout().slot_count == layout.slot_count);
    CHECK(client_view.input_stride() == daemon_view.input_stride());

    // Escribir en un mapeo y leerlo en el otro: mismo objeto de memoria.
    std::memset(daemon_view.input(2), 0xA5, 4096);
    const uint8_t *seen = client_view.input(2);
    CHECK(seen[0] == 0xA5 && seen[4095] == 0xA5);

    // Y un anillo inicializado por el daemon se ve inicializado por el cliente.
    CHECK(client_view.submit_ring().empty());
    CHECK(daemon_view.submit_ring().push(SubmitEntry{1, 7, 42}));
    SubmitEntry entry{};
    CHECK(client_view.submit_ring().pop(entry));
    CHECK(entry.sequence == 7 && entry.enqueue_ns == 42);

    // Un segmento mas pequeno que lo anunciado se rechaza.
    SharedSegment small = SharedSegment::create(4096, "p5hrt-small", error);
    CHECK(small.valid());
    SharedSegment bad = SharedSegment::attach(::dup(small.fd()), 1 << 20, error);
    CHECK(!bad.valid());
}

void test_control_protocol()
{
    section("protocolo de control");

    int pair[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) == 0);

    std::string error;
    HelloPayload hello{};
    hello.protocol_version = kProtocolVersion;
    hello.pid = static_cast<uint32_t>(::getpid());
    CHECK(send_message(pair[0], MessageType::Hello, &hello, sizeof(hello), nullptr, 0, error));

    ReceivedMessage message;
    CHECK(receive_message(pair[1], message, error) == ReceiveResult::Ok);
    CHECK(message.type == MessageType::Hello);
    CHECK(message.as<HelloPayload>() != nullptr);
    CHECK(message.as<HelloPayload>()->pid == hello.pid);
    // Pedir la carga como otro tipo de tamano distinto no debe colar.
    CHECK(message.as<MetricsReplyPayload>() == nullptr);
    CHECK(message.fd_count == 0);

    // Paso de descriptores.
    SegmentLayout layout{};
    CHECK(compute_layout(2, 2, 8192, 4096, layout));
    SharedSegment segment = SharedSegment::create(layout.total_bytes, "p5hrt-fd", error);
    Notifier submit_notifier = Notifier::create(error);
    Notifier complete_notifier = Notifier::create(error);
    CHECK(segment.valid() && submit_notifier.valid() && complete_notifier.valid());

    SessionReadyPayload ready{};
    ready.layout = layout;
    ready.granted_slots = 2;
    ready.granted_in_flight = 2;
    const int fds[3] = {segment.fd(), submit_notifier.fd(), complete_notifier.fd()};
    CHECK(send_message(pair[0], MessageType::SessionReady, &ready, sizeof(ready), fds, 3, error));

    ReceivedMessage session_message;
    CHECK(receive_message(pair[1], session_message, error) == ReceiveResult::Ok);
    CHECK(session_message.type == MessageType::SessionReady);
    CHECK(session_message.fd_count == 3);
    const auto *received_ready = session_message.as<SessionReadyPayload>();
    CHECK(received_ready != nullptr);
    CHECK(received_ready->layout.total_bytes == layout.total_bytes);

    // Los descriptores recibidos son utilizables y apuntan al mismo objeto.
    SharedSegment from_peer =
        SharedSegment::attach(session_message.fds[0], received_ready->layout.total_bytes, error);
    CHECK(from_peer.valid());
    Notifier adopted = Notifier::adopt(session_message.fds[1]);
    submit_notifier.signal();
    CHECK(adopted.wait(1000));
    ::close(session_message.fds[2]);

    // Un mensaje con magia incorrecta se rechaza sin interpretar la carga.
    MessageHeader corrupt{};
    corrupt.magic = 0x12345678;
    corrupt.type = static_cast<uint16_t>(MessageType::Hello);
    corrupt.version = kProtocolVersion;
    corrupt.payload_bytes = 0;
    CHECK(::send(pair[0], &corrupt, sizeof(corrupt), MSG_NOSIGNAL) ==
          static_cast<ssize_t>(sizeof(corrupt)));
    ReceivedMessage rejected;
    CHECK(receive_message(pair[1], rejected, error) == ReceiveResult::Failed);

    // Una longitud declarada que no concuerda con la recibida tampoco pasa.
    MessageHeader lying{};
    lying.magic = kControlMagic;
    lying.type = static_cast<uint16_t>(MessageType::Hello);
    lying.version = kProtocolVersion;
    lying.payload_bytes = 512;
    CHECK(::send(pair[0], &lying, sizeof(lying), MSG_NOSIGNAL) ==
          static_cast<ssize_t>(sizeof(lying)));
    CHECK(receive_message(pair[1], rejected, error) == ReceiveResult::Failed);

    // El cierre del otro extremo se distingue de un error.
    ::close(pair[0]);
    CHECK(receive_message(pair[1], rejected, error) == ReceiveResult::PeerClosed);
    ::close(pair[1]);
}

void test_cross_process()
{
    section("segmento compartido entre procesos");

    std::string error;
    SegmentLayout layout{};
    CHECK(compute_layout(4, 8, 8192, 4096, layout));

    SharedSegment segment = SharedSegment::create(layout.total_bytes, "p5hrt-fork", error);
    CHECK(segment.valid());
    SessionView parent_view;
    CHECK(parent_view.initialize(segment.data(), segment.size(), layout, error));

    Notifier to_child = Notifier::create(error);
    Notifier to_parent = Notifier::create(error);
    CHECK(to_child.valid() && to_parent.valid());

    constexpr uint32_t kRounds = 500;
    // Vaciar antes de bifurcar: con stdout redirigido el buffer va lleno, el
    // hijo hereda una copia y la reemitiria, duplicando la salida del padre y
    // pudiendo tapar una linea de fallo.
    std::fflush(stdout);
    const pid_t child = ::fork();
    CHECK(child >= 0);

    if (child == 0) {
        // Hijo: hace de cliente. Espera envios, transforma la entrada en la
        // salida y anuncia la finalizacion.
        SessionView view;
        std::string child_error;
        if (!view.attach(segment.data(), segment.size(), child_error)) {
            ::_exit(1);
        }
        for (uint32_t i = 0; i < kRounds; ++i) {
            SubmitEntry entry{};
            while (!view.submit_ring().pop(entry)) {
                view.submit_ring().announce_waiting();
                if (!view.submit_ring().empty()) {
                    view.submit_ring().cancel_waiting();
                    continue;
                }
                if (!to_child.wait(5000)) {
                    ::_exit(2);
                }
            }
            const uint8_t *in = view.input(entry.slot);
            uint8_t *out = view.output(entry.slot);
            out[0] = static_cast<uint8_t>(in[0] + 1);

            CompleteEntry done{};
            done.slot = entry.slot;
            done.sequence = entry.sequence;
            done.status = 0;
            done.enqueue_ns = entry.enqueue_ns;
            done.complete_ns = monotonic_ns();
            while (!view.complete_ring().push(done)) {
            }
            if (view.complete_ring().should_wake_consumer()) {
                to_parent.signal();
            }
        }
        ::_exit(0);
    }

    uint32_t completed = 0;
    for (uint32_t i = 0; i < kRounds; ++i) {
        const uint32_t slot = i % layout.slot_count;
        parent_view.input(slot)[0] = static_cast<uint8_t>(i);

        SubmitEntry entry{slot, i, monotonic_ns()};
        while (!parent_view.submit_ring().push(entry)) {
        }
        if (parent_view.submit_ring().should_wake_consumer()) {
            to_child.signal();
        }

        CompleteEntry done{};
        while (!parent_view.complete_ring().pop(done)) {
            parent_view.complete_ring().announce_waiting();
            if (!parent_view.complete_ring().empty()) {
                parent_view.complete_ring().cancel_waiting();
                continue;
            }
            if (!to_parent.wait(5000)) {
                break;
            }
        }
        if (done.sequence == i && parent_view.output(slot)[0] == static_cast<uint8_t>(i + 1)) {
            ++completed;
        }
    }

    int status = 0;
    ::waitpid(child, &status, 0);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
    CHECK(completed == kRounds);
    std::printf("  %u vueltas completas entre procesos\n", completed);
}

} // namespace

int main()
{
    test_layout();
    test_ring_basics();
    test_ring_index_wraparound();
    test_ring_concurrent();
    test_wait_protocol();
    test_notifier();
    test_shared_segment();
    test_control_protocol();
    test_cross_process();

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
