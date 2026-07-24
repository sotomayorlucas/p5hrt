#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

// Fuente de telemetría de la propia Raspberry: la primera fuente no visual de
// MVP 2. Lee /proc a intervalo fijo y produce un vector de features por muestra.
//
// Las features estan elegidas para separar los estados que la aplicacion de
// prueba quiere clasificar: compilacion (CPU y forks altos), descarga o
// transferencia (red alta), escaneo (muchas conexiones), carga intensiva de
// disco (iowait y sectores), reposo (todo bajo).
namespace p5hrt::stream {

// Fuentes de telemetría, cada una un grupo de /proc o /sys que se puede apagar
// por separado (criterio de salida de Beta 1). Apagar una fuente deja sus
// features a cero: el vector conserva su tamaño fijo, solo se anula su aporte.
enum TelemetrySource : uint32_t {
    kSourceCpu = 0,     // /proc/stat: cpu, ctxt, procs_running
    kSourceMemory,      // /proc/meminfo
    kSourceDisk,        // /proc/diskstats
    kSourceNetwork,     // /proc/net/dev
    kSourceProcess,     // recuento de /proc, forks, carga
    kSourceConnections, // /proc/net/tcp{,6}
    kSourceThermal,     // /sys/class/thermal
    kTelemetrySourceCount
};

// Nombre estable de cada fuente, para configuración y para la interfaz.
std::string_view source_name(TelemetrySource source);

// Fuente a la que pertenece cada feature. El apagado de una fuente se comprueba
// contra este mapa en los tests.
TelemetrySource source_of_feature(uint32_t feature);

// Conjunto de fuentes activas. Todas encendidas por defecto. Es el mecanismo de
// apagado por fuente: el lector solo toca /proc de las fuentes activas.
struct SourceSet {
    std::array<bool, kTelemetrySourceCount> enabled;

    static SourceSet all()
    {
        SourceSet set;
        set.enabled.fill(true);
        return set;
    }
    static SourceSet none()
    {
        SourceSet set;
        set.enabled.fill(false);
        return set;
    }

    bool is_on(TelemetrySource source) const { return enabled[source]; }
    void set(TelemetrySource source, bool on) { enabled[source] = on; }

    // Apaga la fuente de nombre `name`. Devuelve false si el nombre no existe.
    bool disable_by_name(std::string_view name);
};

// Orden de las features en el vector. El modelo se entrena con este mismo
// orden, asi que es un contrato: no se reordena sin recompilar el modelo.
enum TelemetryFeature : uint32_t {
    kCpuBusyPct = 0,   // % de CPU no ociosa en el intervalo
    kCpuUserPct,       // % en espacio de usuario
    kCpuSystemPct,     // % en el kernel
    kCpuIowaitPct,     // % esperando E/S
    kLoad1,            // carga media a 1 minuto
    kMemUsedPct,       // 100 * (1 - disponible/total)
    kDiskReadBps,      // bytes/s leidos del disco
    kDiskWriteBps,     // bytes/s escritos
    kNetRxBps,         // bytes/s recibidos
    kNetTxBps,         // bytes/s transmitidos
    kProcCount,        // procesos existentes
    kForkRate,         // procesos creados por segundo
    kCtxtRate,         // cambios de contexto por segundo
    kProcsRunning,     // procesos en estado ejecutable
    kTcpConnCount,     // conexiones TCP (ipv4 + ipv6)
    kThermalC,         // temperatura del SoC en grados
    kTelemetryFeatureCount
};

// Contadores crudos de /proc en un instante. Los acumulativos (cpu, disco, red,
// forks, ctxt) se convierten en rates por diferencia; los gauges (carga,
// memoria, conteos, temperatura) se usan directos.
struct TelemetrySnapshot {
    uint64_t timestamp_ns = 0;

    uint64_t cpu_user = 0, cpu_nice = 0, cpu_system = 0, cpu_idle = 0;
    uint64_t cpu_iowait = 0, cpu_irq = 0, cpu_softirq = 0, cpu_steal = 0;

    uint64_t disk_read_sectors = 0, disk_write_sectors = 0;
    uint64_t net_rx_bytes = 0, net_tx_bytes = 0;
    uint64_t forks = 0, ctxt = 0;

    double load1 = 0.0;
    uint64_t mem_total_kb = 0, mem_available_kb = 0;
    uint32_t proc_count = 0, procs_running = 0, tcp_conn_count = 0;
    double thermal_c = 0.0;
};

// Convierte dos snapshots consecutivos en el vector de features. `out` tiene
// kTelemetryFeatureCount valores. Función pura: sin tocar /proc, testeable con
// snapshots sintéticos. dt se deriva de los timestamps; si es cero o negativo,
// los rates se ponen a cero en vez de dividir por cero.
void compute_features(const TelemetrySnapshot &prev, const TelemetrySnapshot &curr, float *out);

// Lee /proc y rellena un snapshot. El dispositivo de disco y la interfaz de red
// se fijan al construir (mmcblk0 y la primera interfaz con tráfico por defecto).
class TelemetryReader {
public:
    TelemetryReader();
    TelemetryReader(std::string disk_device, std::string net_interface);
    TelemetryReader(std::string disk_device, std::string net_interface, SourceSet sources);

    const std::string &disk_device() const { return disk_device_; }
    const std::string &net_interface() const { return net_interface_; }
    const SourceSet &sources() const { return sources_; }
    void set_sources(SourceSet sources) { sources_ = sources; }

    // Rellena `out` con el estado actual de /proc, solo de las fuentes activas;
    // las apagadas quedan a cero. Devuelve false solo si, estando encendida la
    // fuente de CPU, no se pudo leer /proc/stat (sistema roto). Con la CPU
    // apagada nunca falla: no hay lectura obligatoria.
    bool read(TelemetrySnapshot &out) const;

private:
    std::string disk_device_;
    std::string net_interface_;
    SourceSet sources_ = SourceSet::all();
};

// Autodetecta la interfaz de red con más tráfico recibido (excluyendo lo),
// para no fijar wlan0 o eth0 a ciegas.
std::string detect_default_interface();
std::string detect_default_disk();

} // namespace p5hrt::stream
