#pragma once

#include <cstdint>

namespace p5hrt {

// Contadores del proceso, tomados alrededor de una fase de medicion.
//
// heap_bytes viene de mallinfo2 y es la comprobacion barata del principio
// "cero asignaciones dinamicas despues del calentamiento": si crece durante la
// fase de medicion, alguien esta asignando en el camino critico.
struct ResourceUsage {
    int64_t heap_bytes = 0;
    int64_t max_rss_kb = 0;
    int64_t minor_faults = 0;
    int64_t major_faults = 0;
    int64_t voluntary_switches = 0;
    int64_t involuntary_switches = 0;
    // Tiempo de CPU consumido por el proceso. Dividido entre los fotogramas da
    // el coste real de host por inferencia, que es la cifra que decide si el
    // preprocesamiento empieza a limitar a la NPU.
    int64_t user_us = 0;
    int64_t system_us = 0;
};

ResourceUsage sample_resource_usage();

// Diferencia campo a campo. max_rss_kb se resta igual que el resto, asi que un
// cero significa que la marca de agua no subio durante la fase.
ResourceUsage operator-(const ResourceUsage &after, const ResourceUsage &before);

} // namespace p5hrt
