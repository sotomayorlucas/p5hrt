#pragma once

#include "p5hrt/stream/telemetry.hpp"

#include <array>
#include <cstdint>
#include <string_view>

// Contrato entre la aplicación y el modelo de telemetría: los estados que
// clasifica y la normalización que espera en la entrada. Deben coincidir con
// build_onnx.py (mismos estados, mismo orden) y con la calibración del HEF
// (features normalizadas a ~[0,1]).
namespace p5hrt::homepulse {

// Ventana que el modelo espera: 64 muestras x 16 features. Coincide con la
// entrada NHWC (1,64,16,1) del HEF.
inline constexpr uint32_t kWindowSamples = 64;
inline constexpr uint32_t kFeatures = stream::kTelemetryFeatureCount; // 16
inline constexpr uint32_t kClasses = 8;

inline constexpr std::array<std::string_view, kClasses> kStateNames = {
    "reposo",        "compilacion", "descarga",       "actualizacion",
    "transferencia", "escaneo",     "carga_intensiva", "desconocido",
};

// Escala por feature para normalizar a ~[0,1]: out = raw * scale (offset 0).
// Son rangos plausibles de cada métrica; en un modelo entrenado saldrían de las
// estadísticas del entrenamiento. El orden es el de TelemetryFeature.
inline constexpr std::array<float, kFeatures> kFeatureScale = {
    1.0F / 100.0F,        // kCpuBusyPct    (0-100 %)
    1.0F / 100.0F,        // kCpuUserPct
    1.0F / 100.0F,        // kCpuSystemPct
    1.0F / 100.0F,        // kCpuIowaitPct
    1.0F / 8.0F,          // kLoad1         (~2x nucleos)
    1.0F / 100.0F,        // kMemUsedPct
    1.0F / 100000000.0F,  // kDiskReadBps   (~100 MB/s)
    1.0F / 100000000.0F,  // kDiskWriteBps
    1.0F / 100000000.0F,  // kNetRxBps
    1.0F / 100000000.0F,  // kNetTxBps
    1.0F / 1000.0F,       // kProcCount
    1.0F / 500.0F,        // kForkRate      (forks/s)
    1.0F / 100000.0F,     // kCtxtRate      (cambios de contexto/s)
    1.0F / 16.0F,         // kProcsRunning
    1.0F / 2000.0F,       // kTcpConnCount
    1.0F / 100.0F,        // kThermalC      (grados)
};

} // namespace p5hrt::homepulse
