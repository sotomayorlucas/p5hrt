#pragma once

#include <cstdint>
#include <ctime>

namespace p5hrt {

// Reloj monotonico en nanosegundos.
//
// CLOCK_MONOTONIC y no CLOCK_REALTIME: un ajuste de reloj a mitad de una tanda
// de una hora no puede convertirse en una latencia negativa. Tampoco
// CLOCK_MONOTONIC_RAW, que no esta disciplinado por NTP y deriva respecto del
// resto del sistema.
inline uint64_t monotonic_ns()
{
    timespec now{};
    ::clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<uint64_t>(now.tv_sec) * 1000000000ULL + static_cast<uint64_t>(now.tv_nsec);
}

// Reloj de pared en nanosegundos desde la época Unix. A diferencia de
// monotonic_ns, NO sirve para medir latencias (un ajuste de NTP lo mueve), pero
// es lo que un registro de eventos de 24 h necesita: una marca temporal humana,
// asociable a la hora del día. Se guarda junto a la monotónica, no en su lugar.
inline uint64_t realtime_ns()
{
    timespec now{};
    ::clock_gettime(CLOCK_REALTIME, &now);
    return static_cast<uint64_t>(now.tv_sec) * 1000000000ULL + static_cast<uint64_t>(now.tv_nsec);
}

} // namespace p5hrt
