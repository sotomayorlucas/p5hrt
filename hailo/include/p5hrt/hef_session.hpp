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

// Arenas de tensores provistas desde fuera: las del segmento de memoria
// compartida del daemon. En este modo HefSession no reserva buffers, sino que
// apunta los bindings de HailoRT directamente a esta memoria, de modo que la
// NPU lee de la misma pagina fisica en la que escribio el cliente.
//
// Exige exactamente una entrada y una salida. Empaquetar varios bordes por
// slot dentro de una arena es trabajo del registro de modelos de MVP 3; meterlo
// aqui a medias seria peor que declarar el limite.
struct ExternalArenas {
    uint8_t *input_base = nullptr;
    uint64_t input_stride = 0;
    uint64_t input_arena_bytes = 0; // rango contiguo a registrar para DMA
    uint8_t *output_base = nullptr;
    uint64_t output_stride = 0;
    uint64_t output_arena_bytes = 0;
};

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
    // entre nosotros y el hardware justo donde queremos medir. En multimodelo,
    // en cambio, es lo que permite que varios modelos coexistan en la unica
    // VDevice, asi que el daemon de MVP 3 lo activa.
    bool use_scheduler = false;
    // Vacio: una VDevice unica (HAILO_UNIQUE_VDEVICE_GROUP_ID). Un mismo grupo
    // en varias sesiones comparte la VDevice fisica, que es lo unico que el
    // Hailo permite: dos VDevices distintas no coexisten.
    std::string vdevice_group_id;
    // Scheduler de HailoRT (solo con use_scheduler). Protege el path
    // latency-critico frente a modelos de fondo en la VDevice compartida:
    //  - priority 0..31 (NORMAL=16, MAX=31): a mayor, antes lo despacha el
    //    round-robin. El clasificador va alto; la FFT de fondo, bajo.
    //  - threshold: frames a acumular antes de despachar ese modelo. Batchear
    //    amortiza el costoso cambio de contexto del NPU; 1 = despacha ya (baja
    //    latencia), >1 = mas throughput y menos thrashing de contexto.
    //  - timeout_ms: tope de espera para llenar el threshold.
    uint8_t scheduler_priority = 16; // HAILO_SCHEDULER_PRIORITY_NORMAL
    uint32_t scheduler_threshold = 0;
    uint32_t scheduler_timeout_ms = 0;
    // nullptr: modo propietario, HefSession reserva sus buffers. Si se
    // proporciona, los bindings apuntan a estas arenas externas.
    const ExternalArenas *external = nullptr;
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
    // Cuantización del borde. Para una entrada, es lo que el cliente necesita
    // para convertir su tensor real a los uint8 que el modelo espera.
    float qp_scale = 1.0F;
    float qp_zp = 0.0F;
    float limvals_min = 0.0F;
    float limvals_max = 255.0F;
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
    const uint8_t *output_data(size_t slot, size_t edge) const;
    size_t output_size(size_t edge) const;

    std::optional<double> hw_latency_us();
    std::optional<size_t> async_queue_size() const;

private:
    HefSession() = default;

    // Un buffer por (slot, borde), como par puntero-tamano. Esta indireccion es
    // lo que permite que bindings, DMA y huella funcionen igual tanto si la
    // memoria la posee HefSession como si apunta a la arena compartida.
    struct BufferView {
        uint8_t *data = nullptr;
        size_t size = 0;
    };

    // Region registrada para DMA, para poder deshacer el registro en el orden
    // correcto sin depender de si es propia o externa.
    struct DmaRegion {
        void *address = nullptr;
        size_t size = 0;
        hailo_dma_buffer_direction_t direction;
    };

    BufferView &input_view(size_t slot, size_t edge)
    {
        return input_views_[slot * inputs_.size() + edge];
    }
    const BufferView &input_view(size_t slot, size_t edge) const
    {
        return input_views_[slot * inputs_.size() + edge];
    }
    BufferView &output_view(size_t slot, size_t edge)
    {
        return output_views_[slot * outputs_.size() + edge];
    }
    const BufferView &output_view(size_t slot, size_t edge) const
    {
        return output_views_[slot * outputs_.size() + edge];
    }

    // El orden de declaracion es el orden de destruccion inverso: los buffers
    // propios se declaran primero para que sobrevivan al VDevice que los mapea.
    std::vector<PageBuffer> owned_input_buffers_;
    std::vector<PageBuffer> owned_output_buffers_;

    std::unique_ptr<hailort::VDevice> vdevice_;
    std::shared_ptr<hailort::InferModel> model_;
    std::unique_ptr<hailort::ConfiguredInferModel> configured_;
    std::vector<hailort::ConfiguredInferModel::Bindings> bindings_;

    std::vector<BufferView> input_views_;
    std::vector<BufferView> output_views_;
    std::vector<DmaRegion> dma_regions_;

    std::vector<EdgeInfo> inputs_;
    std::vector<EdgeInfo> outputs_;
    size_t slots_ = 0;
    uint16_t batch_size_ = 0;
    bool external_ = false;
    bool activated_ = false;
};

} // namespace p5hrt
