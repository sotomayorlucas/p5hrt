#pragma once

#include "p5hrt/page_buffer.hpp"

#include <hailo/hailort.hpp>
#include <hailo/infer_model.hpp>
#include <hailo/vdevice.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace p5hrt {

struct SessionOptions {
    std::string hef_path;
    // Vacio: el primer dispositivo disponible.
    std::string device_id;
    // 0: el tamano de batch que traiga el modelo.
    uint16_t batch_size = 0;
    // Bindings preasignados, uno por trabajo en vuelo.
    size_t slots = 1;
    bool aligned_buffers = true;
    bool dma_map = true;
    bool prefault = true;
    bool measure_hw_latency = false;
    // El planificador de HailoRT sobra con un solo modelo y anade una capa
    // entre nosotros y el hardware justo donde queremos medir.
    bool use_scheduler = false;
};

struct EdgeInfo {
    std::string name;
    size_t frame_size = 0;
    bool is_nms = false;
    uint32_t height = 0;
    uint32_t width = 0;
    uint32_t features = 0;
    std::string format_type;
    std::string format_order;
};

// Propiedad de un HEF cargado y de todos sus buffers.
//
// Todo lo que asigna memoria ocurre en create(): mapeos, bindings y buffers
// quedan fijos antes de que empiece a medirse nada. La clase no impone
// politica de ejecucion; expone el ConfiguredInferModel para que quien mida
// decida si va en sincrono o en asincrono y con cuantos trabajos en vuelo.
class HefSession {
public:
    ~HefSession();

    HefSession(const HefSession &) = delete;
    HefSession &operator=(const HefSession &) = delete;

    // Devuelve nullptr y rellena `error` si algo falla. No lanza excepciones
    // hacia fuera: los fallos de HailoRT son datos del entorno.
    static std::unique_ptr<HefSession> create(const SessionOptions &options, std::string &error);

    const std::vector<EdgeInfo> &inputs() const { return inputs_; }
    const std::vector<EdgeInfo> &outputs() const { return outputs_; }
    size_t slots() const { return slots_; }
    size_t input_bytes_per_frame() const;
    size_t output_bytes_per_frame() const;
    uint16_t batch_size() const { return batch_size_; }

    hailort::ConfiguredInferModel &configured() { return *configured_; }
    const hailort::ConfiguredInferModel::Bindings &bindings(size_t slot) const
    {
        return bindings_[slot];
    }

    // Escribe los mismos datos deterministas en las entradas de todos los slots
    // y pone las salidas a cero. Que la entrada sea identica en todos los slots
    // hace que las huellas de salida deban coincidir entre si: es la
    // comprobacion de que el paralelismo no corrompe nada.
    void prepare_buffers(uint64_t seed);

    // FNV-1a de las salidas de un slot. Sirve para comparar esta ejecucion
    // contra la del daemon en MVP 1.
    uint64_t output_fingerprint(size_t slot) const;

    // Acceso directo al buffer de entrada de un slot, para que quien mida pueda
    // simular preprocesamiento escribiendo sobre el tensor real.
    uint8_t *input_data(size_t slot, size_t edge);
    size_t input_size(size_t edge) const;

    std::optional<double> hw_latency_us();
    std::optional<size_t> async_queue_size() const;

private:
    HefSession() = default;

    // El orden de declaracion es el orden de destruccion inverso: los buffers
    // se declaran primero para que sobrevivan al VDevice que los tiene mapeados.
    std::vector<PageBuffer> input_buffers_;
    std::vector<PageBuffer> output_buffers_;

    std::unique_ptr<hailort::VDevice> vdevice_;
    std::shared_ptr<hailort::InferModel> model_;
    std::unique_ptr<hailort::ConfiguredInferModel> configured_;
    std::vector<hailort::ConfiguredInferModel::Bindings> bindings_;

    std::vector<EdgeInfo> inputs_;
    std::vector<EdgeInfo> outputs_;
    size_t slots_ = 0;
    uint16_t batch_size_ = 0;
    bool dma_mapped_ = false;
    bool activated_ = false;
};

} // namespace p5hrt
