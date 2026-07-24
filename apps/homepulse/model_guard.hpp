#pragma once

#include <cstdint>

// Vigilancia de salud del modelo para el auto-rollback en caliente (Feature B).
//
// Usa datos LOCALES por frame (Completion), NO las metricas agregadas del daemon:
// la carga de cron-watch/fft-long en la NPU compartida inflaria un p99 global y
// daria falsos positivos. El trigger PRIMARIO es el FALLO/STALL real (una
// finalizacion no-ok o un timeout de wait_completion) -esa es salud de verdad-.
//
// El drift de LATENCIA es SECUNDARIO y esta APAGADO por defecto (drift_factor=0):
// telemetry-dual y telemetry-v1 corren en la MISMA NPU, asi que una latencia alta
// es contencion o throttling termico, no degradacion del modelo; cambiar de modelo
// no ayudaria. Se deja como opcion de laboratorio, con histeresis, no como default.
namespace p5hrt::homepulse {

class HealthMonitor {
public:
    struct Config {
        uint32_t fail_burst = 5;      // fallos/stalls consecutivos -> fallback (primario)
        double drift_factor = 0.0;    // 0 = drift desactivado; p.ej. 4.0 = 4x baseline
        uint32_t drift_window = 30;   // frames consecutivos sobre umbral (~3s a 10Hz)
        uint32_t warmup_frames = 100; // aprende baseline antes de vigilar drift
    };
    enum class Verdict { Ok, Fallback };
    enum class Reason { None, Fail, Drift };

    explicit HealthMonitor(const Config &c) : cfg_(c) {}

    // Frame exitoso: latencia de inferencia (ns, complete-submit).
    void ingest_ok(uint64_t inference_ns)
    {
        consecutive_fail_ = 0;
        ++frames_;
        if (frames_ <= cfg_.warmup_frames) {
            baseline_ns_ = baseline_ns_ == 0 ? inference_ns : (baseline_ns_ * 7 + inference_ns) / 8;
            over_ = 0;
        } else if (cfg_.drift_factor > 0.0 && baseline_ns_ > 0) {
            const double limit = static_cast<double>(baseline_ns_) * cfg_.drift_factor;
            if (static_cast<double>(inference_ns) > limit) {
                if (++over_ >= cfg_.drift_window && reason_ == Reason::None) {
                    reason_ = Reason::Drift;
                }
            } else {
                over_ = 0;
            }
        }
    }

    // Frame malo: finalizacion no-ok o timeout/stall de wait_completion.
    void ingest_bad()
    {
        over_ = 0;
        if (++consecutive_fail_ >= cfg_.fail_burst && reason_ == Reason::None) {
            reason_ = Reason::Fail;
        }
    }

    Verdict verdict() const { return reason_ == Reason::None ? Verdict::Ok : Verdict::Fallback; }
    Reason reason() const { return reason_; }
    uint64_t baseline_ns() const { return baseline_ns_; }
    uint32_t consecutive_fail() const { return consecutive_fail_; }
    uint64_t frames() const { return frames_; }

    // Tras un swap: rearmar para vigilar el modelo nuevo desde cero.
    void reset_after_switch()
    {
        reason_ = Reason::None;
        consecutive_fail_ = over_ = 0;
        frames_ = 0;
        baseline_ns_ = 0;
    }

private:
    Config cfg_;
    uint64_t frames_ = 0;
    uint64_t baseline_ns_ = 0;
    uint32_t consecutive_fail_ = 0;
    uint32_t over_ = 0;
    Reason reason_ = Reason::None;
};

inline const char *reason_name(HealthMonitor::Reason r)
{
    switch (r) {
    case HealthMonitor::Reason::Fail: return "fallo/stall";
    case HealthMonitor::Reason::Drift: return "drift-latencia";
    default: return "ninguna";
    }
}

} // namespace p5hrt::homepulse
