#include "harness.hpp"

#include "p5hrt/json.hpp"

#include <algorithm>
#include <cstdio>
#include <ostream>
#include <set>
#include <string>

namespace p5hrt::direct {

namespace {

constexpr size_t kLabelWidth = 24;

void heading(std::ostream &out, std::string_view title)
{
    out << "\n" << title << "\n" << std::string(title.size(), '-') << "\n";
}

void field(std::ostream &out, std::string_view label, std::string_view value)
{
    out << "  " << label;
    const size_t padding = label.size() < kLabelWidth ? kLabelWidth - label.size() : 0;
    out << std::string(padding, ' ') << ' ' << value << "\n";
}

std::string describe_edge(const EdgeInfo &edge)
{
    std::string shape = edge.is_nms
                            ? "NMS"
                            : std::to_string(edge.height) + "x" + std::to_string(edge.width) + "x" +
                                  std::to_string(edge.features);
    return shape + " " + edge.format_type + " " + edge.format_order + "  " +
           std::to_string(edge.frame_size) + " B  " + edge.name;
}

std::string hex64(uint64_t value)
{
    char buffer[19];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
    return buffer;
}

std::string describe_thermal(const HostSnapshot &snapshot)
{
    std::string text;
    for (const ThermalZone &zone : snapshot.thermal) {
        char buffer[48];
        std::snprintf(buffer, sizeof(buffer), "%s %.1f C", zone.type.c_str(), zone.celsius);
        text += (text.empty() ? "" : ", ");
        text += buffer;
    }
    return text.empty() ? "(no disponible)" : text;
}

std::string describe_frequencies(const HostSnapshot &snapshot)
{
    std::string text;
    for (const int64_t khz : snapshot.cpu_khz) {
        text += (text.empty() ? "" : " ");
        text += std::to_string(khz / 1000);
    }
    return text.empty() ? "(no disponible)" : text + " MHz";
}

void render_phase_table(const RunReport &report, std::ostream &out)
{
    out << "  modo   vuelo  fotog.      fps       p50       p90       p95       p99       max"
           "        hw\n";
    out << "  ----- ------ ------- --------  --------  --------  --------  --------  --------"
           "  --------\n";
    for (const PhaseResult &phase : report.phases) {
        char line[256];
        char hw[16] = "       -";
        if (phase.hw_latency_us) {
            std::snprintf(hw, sizeof(hw), "%8.1f", *phase.hw_latency_us);
        }
        std::snprintf(line, sizeof(line),
                      "  %-5s %6zu %7zu %8.1f  %8.1f  %8.1f  %8.1f  %8.1f  %8.1f  %s",
                      phase.mode.c_str(), phase.in_flight, phase.frames, phase.fps,
                      phase.latency.p50_us, phase.latency.p90_us, phase.latency.p95_us,
                      phase.latency.p99_us, phase.latency.max_us, hw);
        out << line << "\n";
        if (phase.error) {
            out << "         " << *phase.error << "\n";
        }
    }
    out << "\n  Latencias en microsegundos. En asincrono la latencia incluye la espera en cola,\n"
           "  que es lo que ve la aplicacion; hw es el tiempo dentro del Hailo.\n";
}

void render_resource_table(const RunReport &report, std::ostream &out)
{
    out << "  modo   vuelo    heap D   maxrss D   fallos m.   fallos M.   ctx vol/inv\n";
    out << "  ----- ------ --------- ---------- ----------- ----------- -------------\n";
    for (const PhaseResult &phase : report.phases) {
        char line[256];
        std::snprintf(line, sizeof(line),
                      "  %-5s %6zu %9lld %9lld kB %11lld %11lld  %6lld/%-6lld",
                      phase.mode.c_str(), phase.in_flight,
                      static_cast<long long>(phase.usage.heap_bytes),
                      static_cast<long long>(phase.usage.max_rss_kb),
                      static_cast<long long>(phase.usage.minor_faults),
                      static_cast<long long>(phase.usage.major_faults),
                      static_cast<long long>(phase.usage.voluntary_switches),
                      static_cast<long long>(phase.usage.involuntary_switches));
        out << line << "\n";
    }
    out << "\n  heap D es la variacion de mallinfo2 durante la fase de medicion. Distinto de\n"
           "  cero significa que se asigna memoria despues del calentamiento.\n";
}

} // namespace

void render_text(const RunReport &report, std::ostream &out)
{
    out << "p5hrt-direct " << report.version << " (" << report.git_commit << ")  "
        << report.generated_at_utc << "\n";

    heading(out, "MODELO");
    field(out, "hef", report.model.hef_path);
    for (const EdgeInfo &edge : report.model.inputs) {
        field(out, "entrada", describe_edge(edge));
    }
    for (const EdgeInfo &edge : report.model.outputs) {
        field(out, "salida", describe_edge(edge));
    }
    field(out, "bytes por fotograma",
          "entrada " + std::to_string(report.model.input_bytes_per_frame) + ", salida " +
              std::to_string(report.model.output_bytes_per_frame));
    field(out, "cola asincrona", report.model.async_queue_size
                                     ? std::to_string(*report.model.async_queue_size)
                                     : "(no disponible)");

    heading(out, "CONFIGURACION");
    {
        std::string buffers = report.options.aligned_buffers ? "alineados a pagina" : "SIN alinear";
        buffers += report.options.dma_map ? ", dma_map" : ", sin dma_map";
        buffers += report.options.prefault ? ", pre-tocados" : ", en frio";
        field(out, "buffers", buffers);
    }
    field(out, "planificador", report.options.use_scheduler ? "round robin de HailoRT"
                                                            : "desactivado");
    if (report.options.duration_seconds > 0.0) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.0f s por fase", report.options.duration_seconds);
        field(out, "duracion", buffer);
    } else {
        field(out, "fotogramas por fase", std::to_string(report.options.frames));
    }
    field(out, "calentamiento", std::to_string(report.options.warmup_frames) + " fotogramas");
    field(out, "afinidad", report.options.affinity_cpu >= 0
                               ? "nucleo " + std::to_string(report.options.affinity_cpu)
                               : "sin fijar");
    field(out, "batch", report.options.batch_size > 0
                            ? std::to_string(report.options.batch_size)
                            : "por defecto del modelo");

    heading(out, "RESULTADOS");
    render_phase_table(report, out);

    heading(out, "RECURSOS POR FASE");
    render_resource_table(report, out);

    heading(out, "ENTORNO");
    field(out, "temperatura antes", describe_thermal(report.before));
    field(out, "temperatura despues", describe_thermal(report.after));
    field(out, "frecuencia antes", describe_frequencies(report.before));
    field(out, "frecuencia despues", describe_frequencies(report.after));
    field(out, "governor", report.before.governor);
    field(out, "throttling durante",
          report.after.throttle.any_now()
              ? "SI, la Pi esta limitada ahora mismo"
              : (report.after.throttle.any_since_boot() && !report.before.throttle.any_since_boot()
                     ? "SI, aparecio durante esta ejecucion"
                     : "no"));

    heading(out, "COMPROBACIONES");
    std::set<uint64_t> fingerprints;
    bool slots_agree = true;
    for (const PhaseResult &phase : report.phases) {
        if (phase.error) {
            continue;
        }
        fingerprints.insert(phase.fingerprint);
        slots_agree = slots_agree && phase.fingerprints_agree;
    }
    if (fingerprints.empty()) {
        out << "  [ERROR] ninguna fase produjo resultados.\n";
    } else {
        out << (fingerprints.size() == 1 ? "  [  ok ] " : "  [ERROR] ")
            << "huella de salida "
            << (fingerprints.size() == 1 ? "identica en todas las fases: " + hex64(*fingerprints.begin())
                                         : "distinta entre fases: " + std::to_string(fingerprints.size()) +
                                               " valores")
            << "\n";
        out << (slots_agree ? "  [  ok ] " : "  [ERROR] ")
            << "los slots de un mismo pase "
            << (slots_agree ? "coinciden entre si" : "NO coinciden: el paralelismo corrompe datos")
            << "\n";
    }

    // Lo que delata una asignacion en el camino critico no es un delta de heap
    // distinto de cero, sino uno que crece con el numero de fotogramas. Unos
    // pocos kilobytes de contabilidad interna de HailoRT en toda una fase son
    // ruido; unos pocos bytes por fotograma, no.
    double worst_bytes_per_frame = 0.0;
    size_t truncated = 0;
    for (const PhaseResult &phase : report.phases) {
        if (phase.frames > 0) {
            const double per_frame =
                static_cast<double>(phase.usage.heap_bytes) / static_cast<double>(phase.frames);
            worst_bytes_per_frame = std::max(worst_bytes_per_frame, per_frame);
        }
        truncated += phase.dropped_samples;
    }
    {
        constexpr double kBytesPerFrameLimit = 8.0;
        char buffer[128];
        std::snprintf(buffer, sizeof(buffer), "%.2f bytes de heap por fotograma en el peor caso",
                      worst_bytes_per_frame);
        out << (worst_bytes_per_frame <= kBytesPerFrameLimit ? "  [  ok ] " : "  [AVISO] ")
            << buffer << "\n";
    }
    if (truncated > 0) {
        out << "  [AVISO] " << truncated
            << " muestras no cupieron en el registro; los percentiles describen solo el "
               "principio de la tanda\n";
    }
    if (report.has_errors()) {
        out << "  [ERROR] alguna fase termino con error; ver la tabla de resultados\n";
    }
}

void render_json(const RunReport &report, std::ostream &out)
{
    JsonWriter json(out);
    json.begin_object();
    json.member("schema_version", report.schema_version);
    json.member("generated_at_utc", report.generated_at_utc);
    json.member("version", report.version);
    json.member("git_commit", report.git_commit);
    json.member("build_type", report.build_type);
    json.member("hailort_version", report.hailort_version);

    json.begin_object("options");
    json.member("hef_path", report.options.hef_path);
    json.member("device_id", report.options.device_id);
    json.member("frames", report.options.frames);
    json.member("duration_seconds", report.options.duration_seconds);
    json.member("warmup_frames", report.options.warmup_frames);
    json.member("batch_size", report.options.batch_size);
    json.member("aligned_buffers", report.options.aligned_buffers);
    json.member("dma_map", report.options.dma_map);
    json.member("prefault", report.options.prefault);
    json.member("measure_hw_latency", report.options.measure_hw_latency);
    json.member("use_scheduler", report.options.use_scheduler);
    json.member("affinity_cpu", report.options.affinity_cpu);
    json.member("seed", report.options.seed);
    json.member("timeout_ms", report.options.timeout_ms);
    json.begin_array("in_flight");
    for (const size_t depth : report.options.in_flight) {
        json.element(depth);
    }
    json.end_array();
    json.end_object();

    json.begin_object("model");
    json.member("hef_path", report.model.hef_path);
    json.member("input_bytes_per_frame", report.model.input_bytes_per_frame);
    json.member("output_bytes_per_frame", report.model.output_bytes_per_frame);
    json.member("async_queue_size", report.model.async_queue_size);
    for (const char *key : {"inputs", "outputs"}) {
        const std::vector<EdgeInfo> &edges =
            std::string_view(key) == "inputs" ? report.model.inputs : report.model.outputs;
        json.begin_array(key);
        for (const EdgeInfo &edge : edges) {
            json.begin_object();
            json.member("name", edge.name);
            json.member("frame_size", edge.frame_size);
            json.member("is_nms", edge.is_nms);
            json.member("height", edge.height);
            json.member("width", edge.width);
            json.member("features", edge.features);
            json.member("format_type", edge.format_type);
            json.member("format_order", edge.format_order);
            json.end_object();
        }
        json.end_array();
    }
    json.end_object();

    for (const char *key : {"host_before", "host_after"}) {
        const HostSnapshot &snapshot =
            std::string_view(key) == "host_before" ? report.before : report.after;
        json.begin_object(key);
        json.member("governor", snapshot.governor);
        json.member("throttled_now", snapshot.throttle.any_now());
        json.member("throttled_since_boot", snapshot.throttle.any_since_boot());
        json.member("throttle_raw", snapshot.throttle.raw);
        json.begin_array("thermal");
        for (const ThermalZone &zone : snapshot.thermal) {
            json.begin_object();
            json.member("type", zone.type);
            json.member("celsius", zone.celsius);
            json.end_object();
        }
        json.end_array();
        json.begin_array("cpu_khz");
        for (const int64_t khz : snapshot.cpu_khz) {
            json.element(khz);
        }
        json.end_array();
        json.end_object();
    }

    json.begin_array("phases");
    for (const PhaseResult &phase : report.phases) {
        json.begin_object();
        json.member("mode", phase.mode);
        json.member("in_flight", phase.in_flight);
        json.member("frames", phase.frames);
        json.member("wall_seconds", phase.wall_seconds);
        json.member("fps", phase.fps);
        json.member("hw_latency_us", phase.hw_latency_us);
        json.member("dropped_samples", phase.dropped_samples);
        json.member("fingerprint", hex64(phase.fingerprint));
        json.member("fingerprints_agree", phase.fingerprints_agree);
        json.member("error", phase.error);

        json.begin_object("latency_us");
        json.member("count", phase.latency.count);
        json.member("min", phase.latency.min_us);
        json.member("max", phase.latency.max_us);
        json.member("mean", phase.latency.mean_us);
        json.member("stddev", phase.latency.stddev_us);
        json.member("p50", phase.latency.p50_us);
        json.member("p90", phase.latency.p90_us);
        json.member("p95", phase.latency.p95_us);
        json.member("p99", phase.latency.p99_us);
        json.end_object();

        json.begin_object("usage_delta");
        json.member("heap_bytes", phase.usage.heap_bytes);
        json.member("max_rss_kb", phase.usage.max_rss_kb);
        json.member("minor_faults", phase.usage.minor_faults);
        json.member("major_faults", phase.usage.major_faults);
        json.member("voluntary_switches", phase.usage.voluntary_switches);
        json.member("involuntary_switches", phase.usage.involuntary_switches);
        json.end_object();

        json.end_object();
    }
    json.end_array();

    json.end_object();
    json.finish();
}

} // namespace p5hrt::direct
