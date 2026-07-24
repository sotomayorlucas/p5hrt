#pragma once

#include <cstddef>
#include <cstdint>

// Interfaz de inferencia que el despachador usa, sin saber si detrás hay un
// Hailo o un simulador. El daemon real la implementa envolviendo un HefSession
// por modelo; las pruebas, con un backend que simula latencia. Así la lógica de
// arbitraje multimodelo se valida entera sin el dispositivo.
namespace p5hrt::engine {

struct Completion {
    uint64_t request_id = 0;
    int32_t status = 0; // 0 = éxito
    uint64_t complete_ns = 0;
};

// Un backend atiende a un modelo. El despachador nunca lanza más de capacity()
// trabajos a la vez sobre él, así que launch() no debería fallar por saturación.
class Backend {
public:
    virtual ~Backend() = default;

    virtual uint32_t model_id() const = 0;
    // Trabajos en vuelo simultáneos que admite. El barrido de MVP 0 fijó la
    // profundidad útil; aquí es por modelo.
    virtual uint32_t capacity() const = 0;
    virtual uint32_t in_flight() const = 0;

    // Lanza la inferencia de una solicitud. `token` es opaco para el
    // despachador y lo elige quien envía: el daemon lo usa como el slot -y por
    // tanto la arena del cliente- donde está el tensor de esta solicitud. Así una
    // sesión puede tener varios trabajos en vuelo, cada uno en su slot. Devuelve
    // false si no pudo lanzar.
    virtual bool launch(uint64_t request_id, uint32_t token, uint64_t submit_ns) = 0;

    // Drena hasta `max` finalizaciones listas hacia `out`. Devuelve cuántas.
    virtual size_t poll(Completion *out, size_t max) = 0;
};

} // namespace p5hrt::engine
