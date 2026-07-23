#pragma once

#include "p5hrt/bench/preprocessor.hpp"
#include "p5hrt/cpu_sampler.hpp"
#include "p5hrt/hef_session.hpp"
#include "p5hrt/page_buffer.hpp"
#include "p5hrt/resource_usage.hpp"
#include "p5hrt/stats.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace p5hrt::bench {

enum class Mode { Sync, Async };

struct PassOptions {
    Mode mode = Mode::Async;
    size_t depth = 1;

    // frame_target manda salvo que duration_seconds sea mayor que cero.
    size_t frame_target = 0;
    double duration_seconds = 0.0;

    unsigned timeout_ms = 10000;
    size_t max_samples = 1000000;

    // Carga por rafagas: enviar `burst_frames` seguidos y esperar
    // `burst_gap_us`. Con burst_frames == 0 la carga es constante y se envia
    // tan rapido como el dispositivo acepte.
    size_t burst_frames = 0;
    double burst_gap_us = 0.0;
};

struct PassResult {
    size_t frames = 0;
    double wall_seconds = 0.0;
    double fps = 0.0;
    LatencySummary latency;
    // Coste del preprocesamiento simulado por fotograma. Vacio si no lo hubo.
    std::optional<LatencySummary> prepare;
    size_t dropped_samples = 0;
    size_t failures = 0;
    ResourceUsage usage;
    CpuUtilization cpu;
    std::optional<double> hw_latency_us;
    uint64_t fingerprint = 0;
    bool fingerprints_agree = true;
    std::optional<std::string> error;
};

// Ejecuta pasadas de inferencia sobre una sesion ya cargada.
//
// No reserva nada por pasada mas alla de los registros de latencia, que se
// dimensionan al construirlos. Los buffers de origen del preprocesamiento se
// reservan una sola vez en el constructor.
class Runner {
public:
    // Toma una copia intacta de los tensores de entrada, que sera el origen de
    // todo preprocesamiento posterior. La sesion debe estar ya rellenada y
    // tener al menos tantos slots como la profundidad maxima que se use.
    explicit Runner(HefSession &session);

    // nullptr desactiva el preprocesamiento. Se puede cambiar entre pasadas
    // para barrer distintos costes sobre la misma sesion cargada.
    void set_preprocessor(Preprocessor *preprocessor) { preprocessor_ = preprocessor; }

    // Devuelve las entradas de todos los slots a su contenido original. Hay que
    // llamarlo al cambiar de coste de preprocesamiento: si no, un barrido
    // acumularia transformaciones de una celda a la siguiente.
    void restore_inputs();

    // Con `measure` en false no registra latencias ni recursos: es el
    // calentamiento.
    PassResult run(const PassOptions &options, bool measure);

private:
    void prepare_slot(size_t slot);

    HefSession &session_;
    Preprocessor *preprocessor_ = nullptr;
    std::vector<PageBuffer> sources_;
};

} // namespace p5hrt::bench
