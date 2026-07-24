#pragma once

#include <cstdint>
#include <memory>
#include <string>

// Registro de eventos persistente de HomePulse.
//
// Un anillo circular de tamaño fijo respaldado por un fichero en disco (mmap
// MAP_SHARED). Se reserva entero al abrir: en régimen, append no asigna ni crece
// el fichero, y el registro nunca crece sin límite -al llenarse sobrescribe el
// evento más antiguo, la política natural de una historia acotada-. Sobrevive a
// reinicios: si el fichero ya existe y es compatible, se reusa con su historia
// intacta (criterio de Beta 1: registrar 24 h, arrancar tras reiniciar).
//
// Solo guarda señales agregadas y no sensibles: el estado clasificado, su
// confianza y una instantánea numérica gruesa de la telemetría. Nunca nombres de
// proceso, direcciones ni consultas: no hay contenido sensible que filtrar
// (criterio de Beta 1: no almacenar contenido sensible innecesario).
//
// Un único escritor (el proceso de HomePulse). Los lectores pueden ser otros
// procesos (la interfaz) que mapean el mismo fichero: cada registro lleva su
// número de secuencia, validado al estilo seqlock, así que una lectura en curso
// nunca entrega un registro a medio sobrescribir.
namespace p5hrt::persist {

// Un evento clasificado. Exactamente 64 bytes (una línea de caché); `seq` es la
// primera palabra y se publica en último lugar, es la marca del seqlock.
struct alignas(8) EventRecord {
    uint64_t seq = 0;         // secuencia monótona; 0 = ranura vacía
    uint64_t wall_ns = 0;     // reloj de pared del evento (línea temporal de 24 h)
    uint64_t mono_ns = 0;     // reloj monótono (correlación con métricas de latencia)
    uint32_t state = 0;       // clase clasificada (argmax)
    uint32_t prev_state = 0;  // estado anterior, para reconstruir transiciones
    float confidence = 0.0F;  // separación del top-1 en [0,1]
    uint32_t flags = 0;       // ver EventFlags
    uint8_t snapshot[24] = {}; // telemetría cuantizada por feature (no sensible)
};
static_assert(sizeof(EventRecord) == 64, "EventRecord debe medir una línea de caché");

enum EventFlags : uint32_t {
    kFlagTransition = 1U << 0, // el estado cambió respecto del evento anterior
    kFlagHeartbeat = 1U << 1,  // latido periódico sin cambio de estado
    kFlagLowConfidence = 1U << 2, // el modelo no separó con claridad
    // Marca un registro de corrección (falso positivo): el humano dice que el
    // estado real no era el clasificado. En un registro de correcciones, `state`
    // es el estado correcto, `prev_state` el que predijo el modelo, y `mono_ns`
    // la seq del evento original corregido.
    kFlagCorrection = 1U << 3,
};

// Número máximo de features que caben en el snapshot no sensible de un evento.
inline constexpr uint32_t kSnapshotFeatures = sizeof(EventRecord{}.snapshot);

class EventLog {
public:
    ~EventLog();
    EventLog(const EventLog &) = delete;
    EventLog &operator=(const EventLog &) = delete;

    // Abre el registro en `path`. Si el fichero existe y es compatible (misma
    // versión, tamaño de registro y capacidad), se reusa con su historia; si no
    // existe, se crea; si existe pero es incompatible, se reinicia desde cero.
    // `capacity` se redondea a la potencia de dos mayor o igual. Devuelve nullptr
    // y rellena `error` si falla la E/S.
    static std::unique_ptr<EventLog> open(const std::string &path, uint64_t capacity,
                                          std::string &error);

    // Abre un registro existente solo para lectura, descubriendo su capacidad de
    // la cabecera. No crea ni reinicia el fichero: es la vía del lector (interfaz,
    // volcado) que no debe alterar la historia. append/flush_async no hacen nada
    // sobre un registro abierto así.
    static std::unique_ptr<EventLog> open_readonly(const std::string &path, std::string &error);

    uint64_t capacity() const { return capacity_; }
    const std::string &path() const { return path_; }

    // Total de eventos registrados desde que se creó el fichero. Crece de forma
    // monótona aunque el anillo sobrescriba; el lector lo usa para saber cuántos
    // eventos nuevos hay.
    uint64_t total_appended() const;

    // Lado escritor. Copia `record` a la ranura correspondiente y publica su
    // secuencia. No asigna, no bloquea, no hace syscalls. El campo `seq` de
    // entrada se ignora: lo asigna el registro.
    void append(EventRecord record);

    // Pide al kernel que vuelque las páginas sucias a disco de forma asíncrona.
    // Acota la pérdida ante un corte de corriente sin bloquear. Barato; pensado
    // para llamarse a baja frecuencia (p.ej. una vez por segundo).
    void flush_async();

    // Lado lector. Copia hasta `max` de los eventos más recientes en `out`,
    // ordenados de más antiguo a más nuevo. Devuelve cuántos escribió. Los
    // registros que el escritor lapó durante la copia se omiten (raro).
    size_t read_recent(EventRecord *out, size_t max) const;

private:
    EventLog() = default;

    struct Header;
    Header *header_ = nullptr;
    EventRecord *records_ = nullptr;
    void *mapping_ = nullptr;
    uint64_t mapping_size_ = 0;
    uint64_t capacity_ = 0;
    uint64_t mask_ = 0;
    int fd_ = -1;
    bool read_only_ = false;
    std::string path_;
};

} // namespace p5hrt::persist
