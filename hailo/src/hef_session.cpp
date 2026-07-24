#include "p5hrt/hef_session.hpp"

#include "p5hrt/tensor_hash.hpp"

#include <hailo/hailort_common.hpp>

#include <cstring>

namespace p5hrt {

namespace {

std::string status_text(hailo_status status)
{
    return std::to_string(static_cast<int>(status));
}

EdgeInfo describe(const hailort::InferModel::InferStream &stream)
{
    EdgeInfo edge;
    edge.name = stream.name();
    edge.frame_size = stream.get_frame_size();
    edge.is_nms = stream.is_nms();
    if (!edge.is_nms) {
        const hailo_3d_image_shape_t shape = stream.shape();
        edge.height = shape.height;
        edge.width = shape.width;
        edge.features = shape.features;
    }
    const hailo_format_t format = stream.format();
    edge.format_type = hailort::HailoRTCommon::get_format_type_str(format.type);
    edge.format_order = hailort::HailoRTCommon::get_format_order_str(format.order);
    // La cuantización puede variar por canal; para el uso del cliente basta la
    // del primer canal, que es la del tensor cuando la cuantización es única.
    const std::vector<hailo_quant_info_t> quant = stream.get_quant_infos();
    if (!quant.empty()) {
        edge.qp_scale = quant[0].qp_scale;
        edge.qp_zp = quant[0].qp_zp;
        edge.limvals_min = quant[0].limvals_min;
        edge.limvals_max = quant[0].limvals_max;
    }
    return edge;
}

} // namespace

HefSession::~HefSession()
{
    if (activated_ && configured_) {
        configured_->deactivate();
    }
    // Deshacer los mapeos antes de que se libere la memoria que respaldan.
    // HailoRT exige que la memoria mapeada siga viva hasta que se desmapea; en
    // modo externo, ademas, hay que desmapear antes de que el daemon suelte el
    // segmento compartido.
    if (vdevice_) {
        for (const DmaRegion &region : dma_regions_) {
            vdevice_->dma_unmap(region.address, region.size, region.direction);
        }
    }
}

std::unique_ptr<HefSession> HefSession::create(const SessionOptions &options, std::string &error)
{
    std::unique_ptr<HefSession> session(new HefSession());
    session->slots_ = options.slots > 0 ? options.slots : 1;

    hailo_vdevice_params_t params{};
    if (hailo_init_vdevice_params(&params) != HAILO_SUCCESS) {
        error = "hailo_init_vdevice_params fallo";
        return nullptr;
    }
    params.scheduling_algorithm = options.use_scheduler ? HAILO_SCHEDULING_ALGORITHM_ROUND_ROBIN
                                                        : HAILO_SCHEDULING_ALGORITHM_NONE;
    params.group_id = options.vdevice_group_id.empty() ? HAILO_UNIQUE_VDEVICE_GROUP_ID
                                                       : options.vdevice_group_id.c_str();

    hailo_device_id_t device_id{};
    if (!options.device_id.empty()) {
        if (options.device_id.size() >= sizeof(device_id.id)) {
            error = "identificador de dispositivo demasiado largo: " + options.device_id;
            return nullptr;
        }
        std::memcpy(device_id.id, options.device_id.c_str(), options.device_id.size() + 1);
        params.device_ids = &device_id;
        params.device_count = 1;
    }

    auto vdevice = hailort::VDevice::create(params);
    if (!vdevice) {
        error = "VDevice::create fallo con status " + status_text(vdevice.status()) +
                ". Comprueba que ningun otro proceso tenga el Hailo.";
        return nullptr;
    }
    session->vdevice_ = std::move(vdevice.release());

    auto model = session->vdevice_->create_infer_model(options.hef_path);
    if (!model) {
        error = "create_infer_model fallo con status " + status_text(model.status()) + " para " +
                options.hef_path;
        return nullptr;
    }
    session->model_ = model.release();

    if (options.batch_size > 0) {
        session->model_->set_batch_size(options.batch_size);
    }
    if (options.measure_hw_latency) {
        session->model_->set_hw_latency_measurement_flags(HAILO_LATENCY_MEASURE);
    }

    for (const hailort::InferModel::InferStream &stream : session->model_->inputs()) {
        session->inputs_.push_back(describe(stream));
    }
    for (const hailort::InferModel::InferStream &stream : session->model_->outputs()) {
        session->outputs_.push_back(describe(stream));
    }

    auto configured = session->model_->configure();
    if (!configured) {
        error = "InferModel::configure fallo con status " + status_text(configured.status()) +
                ". Suele significar que el HEF no corresponde a la arquitectura del dispositivo.";
        return nullptr;
    }
    session->configured_ =
        std::make_unique<hailort::ConfiguredInferModel>(std::move(configured.release()));

    // Configurar el scheduler de HailoRT por modelo (solo en multimodelo): la
    // prioridad y el threshold son lo que protege el path latency-critico del
    // batching/context-switch cuando varios modelos comparten la VDevice. Best
    // effort: un fallo aqui degrada a comportamiento por defecto, no es fatal.
    if (options.use_scheduler) {
        session->configured_->set_scheduler_priority(options.scheduler_priority);
        if (options.scheduler_threshold > 0) {
            session->configured_->set_scheduler_threshold(options.scheduler_threshold);
        }
        if (options.scheduler_timeout_ms > 0) {
            session->configured_->set_scheduler_timeout(
                std::chrono::milliseconds(options.scheduler_timeout_ms));
        }
    }

    const size_t input_count = session->inputs_.size();
    const size_t output_count = session->outputs_.size();
    session->external_ = options.external != nullptr;

    // Preparar las vistas de buffer: un par (puntero, tamano) por (slot, borde).
    // A partir de aqui bindings, DMA y huella son identicos en los dos modos.
    session->input_views_.resize(session->slots_ * input_count);
    session->output_views_.resize(session->slots_ * output_count);

    if (session->external_) {
        if (input_count != 1 || output_count != 1) {
            error = "el modo de arena externa exige un modelo de una entrada y una salida; "
                    "este tiene " +
                    std::to_string(input_count) + " y " + std::to_string(output_count);
            return nullptr;
        }
        const ExternalArenas &arena = *options.external;
        if (arena.input_stride < session->inputs_[0].frame_size ||
            arena.output_stride < session->outputs_[0].frame_size) {
            error = "la separacion entre slots de la arena externa es menor que el tensor";
            return nullptr;
        }
        for (size_t slot = 0; slot < session->slots_; ++slot) {
            session->input_view(slot, 0) = {arena.input_base + arena.input_stride * slot,
                                            session->inputs_[0].frame_size};
            session->output_view(slot, 0) = {arena.output_base + arena.output_stride * slot,
                                             session->outputs_[0].frame_size};
        }
        // La arena es contigua: se registra entera de una vez, no slot a slot.
        if (options.dma_map) {
            const hailo_status in = session->vdevice_->dma_map(
                arena.input_base, arena.input_arena_bytes, HAILO_DMA_BUFFER_DIRECTION_H2D);
            if (in != HAILO_SUCCESS) {
                error = "dma_map de la arena de entrada fallo con status " + status_text(in);
                return nullptr;
            }
            session->dma_regions_.push_back(
                {arena.input_base, arena.input_arena_bytes, HAILO_DMA_BUFFER_DIRECTION_H2D});

            const hailo_status out = session->vdevice_->dma_map(
                arena.output_base, arena.output_arena_bytes, HAILO_DMA_BUFFER_DIRECTION_D2H);
            if (out != HAILO_SUCCESS) {
                error = "dma_map de la arena de salida fallo con status " + status_text(out);
                return nullptr;
            }
            session->dma_regions_.push_back(
                {arena.output_base, arena.output_arena_bytes, HAILO_DMA_BUFFER_DIRECTION_D2H});
        }
    } else {
        // Modo propietario: un PageBuffer por slot y por borde. Todo se reserva
        // aqui; despues de este punto el camino de medicion no toca el asignador.
        try {
            session->owned_input_buffers_.reserve(session->slots_ * input_count);
            session->owned_output_buffers_.reserve(session->slots_ * output_count);
            for (size_t slot = 0; slot < session->slots_; ++slot) {
                for (const EdgeInfo &edge : session->inputs_) {
                    session->owned_input_buffers_.emplace_back(edge.frame_size,
                                                               options.aligned_buffers);
                }
                for (const EdgeInfo &edge : session->outputs_) {
                    session->owned_output_buffers_.emplace_back(edge.frame_size,
                                                                options.aligned_buffers);
                }
            }
        } catch (const std::exception &exception) {
            error = std::string("no se pudieron reservar los buffers: ") + exception.what();
            return nullptr;
        }

        for (size_t i = 0; i < session->owned_input_buffers_.size(); ++i) {
            PageBuffer &buffer = session->owned_input_buffers_[i];
            if (options.prefault) {
                buffer.prefault();
            }
            session->input_views_[i] = {buffer.data(), buffer.size()};
            if (options.dma_map) {
                const hailo_status status = session->vdevice_->dma_map(
                    buffer.mapping(), buffer.mapping_size(), HAILO_DMA_BUFFER_DIRECTION_H2D);
                if (status != HAILO_SUCCESS) {
                    error = "dma_map de entrada fallo con status " + status_text(status);
                    return nullptr;
                }
                session->dma_regions_.push_back({buffer.mapping(), buffer.mapping_size(),
                                                 HAILO_DMA_BUFFER_DIRECTION_H2D});
            }
        }
        for (size_t i = 0; i < session->owned_output_buffers_.size(); ++i) {
            PageBuffer &buffer = session->owned_output_buffers_[i];
            if (options.prefault) {
                buffer.prefault();
            }
            session->output_views_[i] = {buffer.data(), buffer.size()};
            if (options.dma_map) {
                const hailo_status status = session->vdevice_->dma_map(
                    buffer.mapping(), buffer.mapping_size(), HAILO_DMA_BUFFER_DIRECTION_D2H);
                if (status != HAILO_SUCCESS) {
                    error = "dma_map de salida fallo con status " + status_text(status);
                    return nullptr;
                }
                session->dma_regions_.push_back({buffer.mapping(), buffer.mapping_size(),
                                                 HAILO_DMA_BUFFER_DIRECTION_D2H});
            }
        }
    }

    session->bindings_.reserve(session->slots_);
    for (size_t slot = 0; slot < session->slots_; ++slot) {
        auto bindings = session->configured_->create_bindings();
        if (!bindings) {
            error = "create_bindings fallo con status " + status_text(bindings.status());
            return nullptr;
        }
        for (size_t edge = 0; edge < input_count; ++edge) {
            const BufferView &view = session->input_view(slot, edge);
            auto stream = bindings->input(session->inputs_[edge].name);
            if (!stream) {
                error = "bindings.input(" + session->inputs_[edge].name + ") fallo con status " +
                        status_text(stream.status());
                return nullptr;
            }
            const hailo_status status =
                stream->set_buffer(hailort::MemoryView(view.data, view.size));
            if (status != HAILO_SUCCESS) {
                error = "set_buffer de entrada fallo con status " + status_text(status);
                return nullptr;
            }
        }
        for (size_t edge = 0; edge < output_count; ++edge) {
            const BufferView &view = session->output_view(slot, edge);
            auto stream = bindings->output(session->outputs_[edge].name);
            if (!stream) {
                error = "bindings.output(" + session->outputs_[edge].name + ") fallo con status " +
                        status_text(stream.status());
                return nullptr;
            }
            const hailo_status status =
                stream->set_buffer(hailort::MemoryView(view.data, view.size));
            if (status != HAILO_SUCCESS) {
                error = "set_buffer de salida fallo con status " + status_text(status);
                return nullptr;
            }
        }
        session->bindings_.push_back(std::move(bindings.release()));
    }

    // Sin planificador hay que tomar el dispositivo explicitamente.
    if (!options.use_scheduler) {
        const hailo_status status = session->configured_->activate();
        if (status != HAILO_SUCCESS) {
            error = "ConfiguredInferModel::activate fallo con status " + status_text(status);
            return nullptr;
        }
        session->activated_ = true;
    }

    session->batch_size_ = options.batch_size;
    return session;
}

size_t HefSession::input_bytes_per_frame() const
{
    size_t total = 0;
    for (const EdgeInfo &edge : inputs_) {
        total += edge.frame_size;
    }
    return total;
}

size_t HefSession::output_bytes_per_frame() const
{
    size_t total = 0;
    for (const EdgeInfo &edge : outputs_) {
        total += edge.frame_size;
    }
    return total;
}

void HefSession::prepare_buffers(uint64_t seed)
{
    const size_t input_count = inputs_.size();
    for (size_t slot = 0; slot < slots_; ++slot) {
        for (size_t edge = 0; edge < input_count; ++edge) {
            const BufferView &view = input_view(slot, edge);
            // La misma semilla por borde en todos los slots: entradas identicas.
            fill_deterministic(view.data, view.size, seed + edge);
        }
    }
    // Las salidas a cero para que la huella no dependa de restos anteriores en
    // la cola de un tensor NMS que no se rellena entero.
    for (const BufferView &view : output_views_) {
        std::memset(view.data, 0, view.size);
    }
}

uint64_t HefSession::output_fingerprint(size_t slot) const
{
    uint64_t hash = kFnvOffsetBasis;
    const size_t output_count = outputs_.size();
    for (size_t edge = 0; edge < output_count; ++edge) {
        const BufferView &view = output_view(slot, edge);
        hash = fnv1a(view.data, view.size, hash);
    }
    return hash;
}

uint8_t *HefSession::input_data(size_t slot, size_t edge)
{
    return input_view(slot, edge).data;
}

size_t HefSession::input_size(size_t edge) const
{
    return inputs_[edge].frame_size;
}

const uint8_t *HefSession::output_data(size_t slot, size_t edge) const
{
    return output_view(slot, edge).data;
}

size_t HefSession::output_size(size_t edge) const
{
    return outputs_[edge].frame_size;
}

std::optional<double> HefSession::hw_latency_us()
{
    auto measurement = configured_->get_hw_latency_measurement();
    if (!measurement) {
        return std::nullopt;
    }
    return static_cast<double>(measurement->avg_hw_latency.count()) / 1000.0;
}

std::optional<size_t> HefSession::async_queue_size() const
{
    auto size = configured_->get_async_queue_size();
    if (!size) {
        return std::nullopt;
    }
    return size.value();
}

} // namespace p5hrt
