#include "p5hrt/persist/event_log.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>

namespace p5hrt::persist {

// Cabecera del fichero, una línea de caché, seguida de `capacity` EventRecord.
struct EventLog::Header {
    uint64_t magic;       // identifica el formato
    uint32_t version;     // versión del formato
    uint32_t record_size; // sizeof(EventRecord), para rechazar ficheros ajenos
    uint64_t capacity;    // número de ranuras (potencia de dos)
    uint64_t write_seq;   // total de eventos registrados; atómico en la práctica
    uint8_t reserved[32];
};

namespace {

constexpr uint64_t kMagic = 0x50354852544556ULL; // "P5HRTEV"
constexpr uint32_t kVersion = 1;
constexpr int kWords = sizeof(EventRecord) / sizeof(uint64_t); // 8

uint64_t round_up_pow2(uint64_t value)
{
    uint64_t result = 1;
    while (result < value) {
        result <<= 1;
    }
    return result;
}

std::string errno_text(const char *what)
{
    return std::string(what) + " fallo: " + std::strerror(errno);
}

// El registro se ve como kWords palabras de 64 bits. Igual que en SampleHistory,
// los accesos concurrentes van por atomic_ref: correcto según el modelo de
// memoria y limpio para ThreadSanitizer, y en ARM64 relaxed es la misma
// instrucción que un acceso plano. La consistencia NO la da un seqlock por
// ranura -tiene una ventana de lectura rota cuando el escritor pisa la carga
// útil antes que la versión-, sino la validación del índice global de escritura
// al estilo SampleHistory: se comprueba que el escritor no lapó el rango copiado.
void store_words_relaxed(EventRecord &slot, const EventRecord &src)
{
    auto *dst = reinterpret_cast<uint64_t *>(&slot);
    const auto *words = reinterpret_cast<const uint64_t *>(&src);
    for (int i = 0; i < kWords; ++i) {
        std::atomic_ref<uint64_t>(dst[i]).store(words[i], std::memory_order_relaxed);
    }
}

void load_words_relaxed(const EventRecord &slot, EventRecord &out)
{
    auto *src = reinterpret_cast<uint64_t *>(const_cast<EventRecord *>(&slot));
    auto *dst = reinterpret_cast<uint64_t *>(&out);
    for (int i = 0; i < kWords; ++i) {
        dst[i] = std::atomic_ref<uint64_t>(src[i]).load(std::memory_order_relaxed);
    }
}

} // namespace

EventLog::~EventLog()
{
    if (mapping_ != nullptr) {
        ::munmap(mapping_, mapping_size_);
    }
    if (fd_ >= 0) {
        ::close(fd_);
    }
}

std::unique_ptr<EventLog> EventLog::open(const std::string &path, uint64_t capacity,
                                         std::string &error)
{
    static_assert(sizeof(Header) == 64, "la cabecera debe medir una línea de caché");
    if (capacity == 0) {
        error = "capacidad cero";
        return nullptr;
    }
    const uint64_t cap = round_up_pow2(capacity);
    const uint64_t bytes = sizeof(Header) + cap * sizeof(EventRecord);

    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        error = errno_text("open");
        return nullptr;
    }

    struct stat info {};
    if (::fstat(fd, &info) != 0) {
        error = errno_text("fstat");
        ::close(fd);
        return nullptr;
    }

    // Se reusa el fichero solo si ya tiene el tamaño exacto de esta configuración
    // y una cabecera compatible; en cualquier otro caso se (re)inicializa. Un
    // fichero de otra capacidad o formato se reinicia en vez de dar basura.
    bool reuse = false;
    if (static_cast<uint64_t>(info.st_size) == bytes) {
        Header probe{};
        if (::pread(fd, &probe, sizeof(probe), 0) == static_cast<ssize_t>(sizeof(probe)) &&
            probe.magic == kMagic && probe.version == kVersion &&
            probe.record_size == sizeof(EventRecord) && probe.capacity == cap) {
            reuse = true;
        }
    }
    if (!reuse) {
        if (::ftruncate(fd, 0) != 0 || ::ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
            error = errno_text("ftruncate");
            ::close(fd);
            return nullptr;
        }
    }

    void *data = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        error = errno_text("mmap");
        ::close(fd);
        return nullptr;
    }

    auto log = std::unique_ptr<EventLog>(new EventLog());
    log->fd_ = fd;
    log->mapping_ = data;
    log->mapping_size_ = bytes;
    log->capacity_ = cap;
    log->mask_ = cap - 1;
    log->path_ = path;
    log->header_ = static_cast<Header *>(data);
    log->records_ = reinterpret_cast<EventRecord *>(static_cast<uint8_t *>(data) + sizeof(Header));

    if (!reuse) {
        Header fresh{};
        fresh.magic = kMagic;
        fresh.version = kVersion;
        fresh.record_size = sizeof(EventRecord);
        fresh.capacity = cap;
        fresh.write_seq = 0;
        *log->header_ = fresh;
    }
    return log;
}

std::unique_ptr<EventLog> EventLog::open_readonly(const std::string &path, std::string &error)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        error = errno_text("open");
        return nullptr;
    }
    Header head{};
    if (::pread(fd, &head, sizeof(head), 0) != static_cast<ssize_t>(sizeof(head))) {
        error = "no se pudo leer la cabecera";
        ::close(fd);
        return nullptr;
    }
    if (head.magic != kMagic || head.version != kVersion ||
        head.record_size != sizeof(EventRecord) || head.capacity == 0) {
        error = "cabecera de registro de eventos no reconocida";
        ::close(fd);
        return nullptr;
    }
    const uint64_t bytes = sizeof(Header) + head.capacity * sizeof(EventRecord);
    struct stat info {};
    if (::fstat(fd, &info) != 0 || static_cast<uint64_t>(info.st_size) < bytes) {
        error = "el fichero es más corto que su cabecera";
        ::close(fd);
        return nullptr;
    }

    void *data = ::mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        error = errno_text("mmap");
        ::close(fd);
        return nullptr;
    }

    auto log = std::unique_ptr<EventLog>(new EventLog());
    log->fd_ = fd;
    log->mapping_ = data;
    log->mapping_size_ = bytes;
    log->capacity_ = head.capacity;
    log->mask_ = head.capacity - 1;
    log->read_only_ = true;
    log->path_ = path;
    log->header_ = static_cast<Header *>(data);
    log->records_ = reinterpret_cast<EventRecord *>(static_cast<uint8_t *>(data) + sizeof(Header));
    return log;
}

uint64_t EventLog::total_appended() const
{
    return std::atomic_ref<uint64_t>(header_->write_seq).load(std::memory_order_acquire);
}

void EventLog::append(EventRecord record)
{
    if (read_only_) {
        return; // un registro de solo lectura no se escribe
    }
    const uint64_t prev = std::atomic_ref<uint64_t>(header_->write_seq).load(std::memory_order_relaxed);
    const uint64_t seq = prev + 1; // secuencias 1-basadas
    const uint64_t pos = (seq - 1) & mask_;

    record.seq = seq; // la seq queda en el propio registro, como identidad estable
    store_words_relaxed(records_[pos], record);

    // release: el lector que vea este write_seq verá también el registro.
    std::atomic_ref<uint64_t>(header_->write_seq).store(seq, std::memory_order_release);
}

void EventLog::flush_async()
{
    if (!read_only_ && mapping_ != nullptr) {
        ::msync(mapping_, mapping_size_, MS_ASYNC);
    }
}

size_t EventLog::read_recent(EventRecord *out, size_t max) const
{
    if (out == nullptr || max == 0) {
        return 0;
    }
    // acquire: las copias de registros que siguen no se reordenan por encima de
    // esta carga, así que ven el anillo al menos hasta w0.
    const uint64_t w0 = std::atomic_ref<uint64_t>(header_->write_seq).load(std::memory_order_acquire);
    if (w0 == 0) {
        return 0;
    }
    uint64_t count = w0 < capacity_ ? w0 : capacity_;
    if (count > max) {
        count = max;
    }
    const uint64_t start = w0 - count; // índice 0-basado del más antiguo a copiar

    for (uint64_t i = 0; i < count; ++i) {
        const uint64_t pos = (start + i) & mask_;
        load_words_relaxed(records_[pos], out[i]);
    }

    // Un fence de adquisición mantiene las copias por encima de la relectura del
    // índice: sin él, una copia podría hundirse por debajo de w1 y leer bytes ya
    // sobrescritos sin que la validación lo note. Mismo argumento que
    // SampleHistory::snapshot_last.
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t w1 = std::atomic_ref<uint64_t>(header_->write_seq).load(std::memory_order_relaxed);

    // El rango copiado es [w0-count, w0). El escritor, ahora en w1, ha
    // sobrescrito [w1-capacity, w1). Sigue intacto solo si no entró en el rango:
    // w1 - w0 <= capacity - count. Si escribió más durante la copia, el más
    // antiguo fue pisado y se rechaza el lote entero.
    if ((w1 - w0) > (capacity_ - count)) {
        return 0;
    }
    return static_cast<size_t>(count);
}

} // namespace p5hrt::persist
