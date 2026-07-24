#pragma once

#include "p5hrt/hailo_backend.hpp"
#include "p5hrt/hef_session.hpp"
#include "p5hrt/ipc/notifier.hpp"
#include "p5hrt/ipc/session_view.hpp"
#include "p5hrt/ipc/shared_segment.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace p5hrt::mm {

// Una sesión de cliente en el daemon multimodelo. A diferencia de MVP 1, no
// tiene hilo de despacho propio: un único despachador central atiende a todas
// las sesiones. La sesión solo posee su segmento, su modelo y su backend.
//
// El backend comparte la VDevice con los de las demás sesiones (mismo group_id)
// y usa el planificador de HailoRT, que es lo único que permite que varios
// modelos coexistan en el único Hailo físico.
struct MmSession {
    uint32_t id = 0;      // id de sesión, único; hace de model_id para el Engine
    int socket = -1;
    std::string model_name;
    uint8_t priority = 5;

    ipc::SharedSegment segment;
    ipc::SessionView view;
    ipc::Notifier submit_notifier;   // cliente -> daemon
    ipc::Notifier complete_notifier; // daemon -> cliente

    std::unique_ptr<HefSession> model;
    std::unique_ptr<HailoBackend> backend;

    ExternalArenas arenas{};
    uint32_t granted_slots = 0;
    uint32_t granted_in_flight = 0;
    uint32_t next_sequence = 0; // para asignar ids de solicitud únicos

    // Marcada para cierre: el despachador deja de drenar sus envíos y la retira
    // cuando su backend no tiene nada en vuelo.
    bool closing = false;
};

} // namespace p5hrt::mm
