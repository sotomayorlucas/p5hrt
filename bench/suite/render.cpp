#include "suite.hpp"

#include "p5hrt/json.hpp"

#include <cstdio>
#include <ostream>

namespace p5hrt::suite {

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

std::string join(const std::vector<size_t> &values)
{
    std::string text;
    for (const size_t value : values) {
        text += (text.empty() ? "" : ",") + std::to_string(value);
    }
    return text;
}

void render_matrix(const SuiteReport &report, std::ostream &out)
{
    out << "  modo  vuelo  prep     fps  disp%      p50      p99  disp99%    prep      hw"
           "   CPU%  us/fot\n";
    out << "  ----- ----- ----- ------- ------  -------  -------  -------  ------  ------"
           "  -----  ------\n";
    for (const Cell &cell : report.cells) {
        char prepare[12] = "     -";
        if (cell.preprocess_passes > 0) {
            std::snprintf(prepare, sizeof(prepare), "%6.0f", cell.prepare_p50_us);
        }
        char hardware[12] = "     -";
        if (cell.hw_latency_us > 0.0) {
            std::snprintf(hardware, sizeof(hardware), "%6.0f", cell.hw_latency_us);
        }
        char line[256];
        std::snprintf(line, sizeof(line),
                      "  %-5s %5zu %5zu %7.1f %5.1f%%  %7.1f  %7.1f  %6.1f%%  %s  %s  %5.1f  %6.0f",
                      cell.mode.c_str(), cell.depth, cell.preprocess_passes, cell.fps.mean,
                      cell.fps.spread_percent, cell.p50_us.mean, cell.p99_us.mean,
                      cell.p99_us.spread_percent, prepare, hardware, cell.cpu_percent,
                      cell.host_us_per_frame);
        out << line << "\n";
        if (cell.ok_runs != cell.runs.size()) {
            for (const RunSample &sample : cell.runs) {
                if (sample.error) {
                    out << "        " << *sample.error << "\n";
                    break;
                }
            }
        }
    }
    out << "\n  Latencias en microsegundos, medias de las repeticiones correctas. disp% es\n"
           "  (max - min) / media entre repeticiones: mide si la cifra sirve para comparar\n"
           "  tandas o es ruido. prep es el coste del preprocesamiento simulado por\n"
           "  fotograma; us/fot es el tiempo de CPU del proceso por inferencia.\n";
}

} // namespace

void render_text(const SuiteReport &report, std::ostream &out)
{
    out << "p5hrt-bench " << report.version << " (" << report.git_commit << ")  "
        << report.generated_at_utc << "\n";

    heading(out, "MODELO");
    field(out, "hef", report.model.hef_path);
    field(out, "bytes por fotograma",
          "entrada " + std::to_string(report.model.input_bytes_per_frame) + ", salida " +
              std::to_string(report.model.output_bytes_per_frame));
    field(out, "cola asincrona", report.model.async_queue_size
                                     ? std::to_string(*report.model.async_queue_size)
                                     : "(no disponible)");

    heading(out, "MATRIZ");
    field(out, "profundidades", join(report.options.in_flight));
    field(out, "preprocesamiento", join(report.options.preprocess_passes) + " pasadas");
    field(out, "repeticiones", std::to_string(report.options.repeat));
    if (report.options.duration_seconds > 0.0) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.0f s por ejecucion",
                      report.options.duration_seconds);
        field(out, "duracion", buffer);
    } else {
        field(out, "fotogramas", std::to_string(report.options.frames) + " por ejecucion");
    }
    field(out, "calentamiento", std::to_string(report.options.warmup_frames) + " fotogramas");
    if (report.options.burst_frames > 0) {
        char buffer[96];
        std::snprintf(buffer, sizeof(buffer), "%zu fotogramas y %.0f us de pausa",
                      report.options.burst_frames, report.options.burst_gap_us);
        field(out, "rafagas", buffer);
    } else {
        field(out, "carga", "constante");
    }
    field(out, "afinidad", report.options.affinity_cpu >= 0
                               ? "nucleo " + std::to_string(report.options.affinity_cpu)
                               : "sin fijar");
    field(out, "governor", report.before.governor);

    heading(out, "RESULTADOS");
    render_matrix(report, out);

    heading(out, "ENTORNO");
    for (const char *when : {"antes", "despues"}) {
        const bench::HostSnapshot &snapshot =
            std::string_view(when) == "antes" ? report.before : report.after;
        std::string text;
        for (const ThermalZone &zone : snapshot.thermal) {
            char buffer[48];
            std::snprintf(buffer, sizeof(buffer), "%s %.1f C", zone.type.c_str(), zone.celsius);
            text += (text.empty() ? "" : ", ");
            text += buffer;
        }
        field(out, std::string("temperatura ") + when, text.empty() ? "(no disponible)" : text);
    }

    heading(out, "AVISOS");
    if (report.warnings.empty()) {
        out << "  ninguno\n";
    }
    for (const std::string &warning : report.warnings) {
        out << "  [AVISO] " << warning << "\n";
    }
}

void render_json(const SuiteReport &report, std::ostream &out)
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
    json.member("repeat", report.options.repeat);
    json.member("frames", report.options.frames);
    json.member("duration_seconds", report.options.duration_seconds);
    json.member("warmup_frames", report.options.warmup_frames);
    json.member("burst_frames", report.options.burst_frames);
    json.member("burst_gap_us", report.options.burst_gap_us);
    json.member("include_sync", report.options.include_sync);
    json.member("batch_size", report.options.batch_size);
    json.member("affinity_cpu", report.options.affinity_cpu);
    json.member("max_samples", report.options.max_samples);
    json.begin_array("in_flight");
    for (const size_t depth : report.options.in_flight) {
        json.element(depth);
    }
    json.end_array();
    json.begin_array("preprocess_passes");
    for (const size_t passes : report.options.preprocess_passes) {
        json.element(passes);
    }
    json.end_array();
    json.end_object();

    json.begin_object("model");
    json.member("hef_path", report.model.hef_path);
    json.member("input_bytes_per_frame", report.model.input_bytes_per_frame);
    json.member("output_bytes_per_frame", report.model.output_bytes_per_frame);
    json.member("async_queue_size", report.model.async_queue_size);
    json.end_object();

    for (const char *key : {"host_before", "host_after"}) {
        const bench::HostSnapshot &snapshot =
            std::string_view(key) == "host_before" ? report.before : report.after;
        json.begin_object(key);
        json.member("governor", snapshot.governor);
        json.member("throttled_now", snapshot.throttle.any_now());
        json.member("throttled_since_boot", snapshot.throttle.any_since_boot());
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

    json.begin_array("cells");
    for (const Cell &cell : report.cells) {
        json.begin_object();
        json.member("mode", cell.mode);
        json.member("depth", cell.depth);
        json.member("preprocess_passes", cell.preprocess_passes);
        json.member("ok_runs", cell.ok_runs);
        json.member("total_runs", cell.runs.size());
        json.member("prepare_p50_us", cell.prepare_p50_us);
        json.member("cpu_percent", cell.cpu_percent);
        json.member("host_us_per_frame", cell.host_us_per_frame);
        json.member("hw_latency_us", cell.hw_latency_us);
        json.member("fingerprint_stable", cell.fingerprint_stable);

        for (const char *key : {"fps", "p50_us", "p99_us"}) {
            const std::string_view name(key);
            const Aggregate &value = name == "fps" ? cell.fps
                                     : name == "p50_us" ? cell.p50_us
                                                        : cell.p99_us;
            json.begin_object(key);
            json.member("mean", value.mean);
            json.member("min", value.min);
            json.member("max", value.max);
            json.member("spread_percent", value.spread_percent);
            json.end_object();
        }

        json.begin_array("runs");
        for (const RunSample &sample : cell.runs) {
            json.begin_object();
            json.member("fps", sample.fps);
            json.member("frames", sample.frames);
            json.member("wall_seconds", sample.wall_seconds);
            json.member("p50_us", sample.latency.p50_us);
            json.member("p90_us", sample.latency.p90_us);
            json.member("p95_us", sample.latency.p95_us);
            json.member("p99_us", sample.latency.p99_us);
            json.member("max_us", sample.latency.max_us);
            json.member("prepare_p50_us",
                        sample.prepare ? std::optional<double>(sample.prepare->p50_us)
                                       : std::nullopt);
            json.member("hw_latency_us", sample.hw_latency_us);
            json.member("cpu_percent", sample.cpu.aggregate_percent);
            json.member("user_us", sample.usage.user_us);
            json.member("system_us", sample.usage.system_us);
            json.member("heap_bytes", sample.usage.heap_bytes);
            json.member("dropped_samples", sample.dropped_samples);
            json.member("fingerprints_agree", sample.fingerprints_agree);
            json.member("error", sample.error);
            json.begin_array("cpu_per_core_percent");
            for (const double percent : sample.cpu.per_core_percent) {
                json.element(percent);
            }
            json.end_array();
            json.end_object();
        }
        json.end_array();
        json.end_object();
    }
    json.end_array();

    json.begin_array("warnings");
    for (const std::string &warning : report.warnings) {
        json.element(warning);
    }
    json.end_array();

    json.end_object();
    json.finish();
}

} // namespace p5hrt::suite
