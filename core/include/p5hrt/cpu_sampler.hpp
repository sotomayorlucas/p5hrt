#pragma once

#include <cstdint>
#include <vector>

namespace p5hrt {

// Contadores acumulados de /proc/stat, en jiffies.
struct CpuTimes {
    int64_t user = 0;
    int64_t nice = 0;
    int64_t system = 0;
    int64_t idle = 0;
    int64_t iowait = 0;
    int64_t irq = 0;
    int64_t softirq = 0;
    int64_t steal = 0;

    int64_t total() const;
    // Todo lo que no es idle ni iowait. iowait cuenta como inactivo porque el
    // nucleo esta disponible para otro trabajo mientras espera.
    int64_t busy() const;
};

struct CpuSnapshot {
    CpuTimes aggregate;
    std::vector<CpuTimes> per_core;
};

struct CpuUtilization {
    double aggregate_percent = 0.0;
    std::vector<double> per_core_percent = {};
};

CpuSnapshot sample_cpu();

// Ocupacion entre dos instantes. Devuelve ceros si los contadores no avanzaron
// o si el numero de nucleos cambio entre muestras.
CpuUtilization utilization(const CpuSnapshot &before, const CpuSnapshot &after);

} // namespace p5hrt
