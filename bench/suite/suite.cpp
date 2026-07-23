#include "suite.hpp"

#include <algorithm>
#include <memory>
#include <ostream>

#ifndef P5HRT_VERSION
#define P5HRT_VERSION "desconocida"
#endif
#ifndef P5HRT_GIT_COMMIT
#define P5HRT_GIT_COMMIT "unknown"
#endif
#ifndef P5HRT_BUILD_TYPE
#define P5HRT_BUILD_TYPE "unknown"
#endif
#ifndef P5HRT_HAILORT_BUILD_VERSION
#define P5HRT_HAILORT_BUILD_VERSION "unknown"
#endif

namespace p5hrt::suite {

namespace {

Aggregate aggregate_of(const std::vector<double> &values)
{
    Aggregate result;
    if (values.empty()) {
        return result;
    }
    double sum = 0.0;
    result.min = values.front();
    result.max = values.front();
    for (const double value : values) {
        sum += value;
        result.min = std::min(result.min, value);
        result.max = std::max(result.max, value);
    }
    result.mean = sum / static_cast<double>(values.size());
    if (result.mean != 0.0) {
        result.spread_percent = 100.0 * (result.max - result.min) / result.mean;
    }
    return result;
}

void summarize(Cell &cell)
{
    std::vector<double> fps;
    std::vector<double> p50;
    std::vector<double> p99;
    double prepare_sum = 0.0;
    double cpu_sum = 0.0;
    double host_us_sum = 0.0;
    double hw_sum = 0.0;
    size_t hw_count = 0;
    std::optional<uint64_t> reference_fingerprint;

    for (const RunSample &sample : cell.runs) {
        if (sample.error) {
            continue;
        }
        ++cell.ok_runs;
        fps.push_back(sample.fps);
        p50.push_back(sample.latency.p50_us);
        p99.push_back(sample.latency.p99_us);
        if (sample.prepare) {
            prepare_sum += sample.prepare->p50_us;
        }
        cpu_sum += sample.cpu.aggregate_percent;
        if (sample.frames > 0) {
            host_us_sum += static_cast<double>(sample.usage.user_us + sample.usage.system_us) /
                           static_cast<double>(sample.frames);
        }
        if (sample.hw_latency_us) {
            hw_sum += *sample.hw_latency_us;
            ++hw_count;
        }
        if (!reference_fingerprint) {
            reference_fingerprint = sample.fingerprint;
        } else if (*reference_fingerprint != sample.fingerprint) {
            cell.fingerprint_stable = false;
        }
        cell.fingerprint_stable = cell.fingerprint_stable && sample.fingerprints_agree;
    }

    if (cell.ok_runs == 0) {
        return;
    }
    const double count = static_cast<double>(cell.ok_runs);
    cell.fps = aggregate_of(fps);
    cell.p50_us = aggregate_of(p50);
    cell.p99_us = aggregate_of(p99);
    cell.prepare_p50_us = prepare_sum / count;
    cell.cpu_percent = cpu_sum / count;
    cell.host_us_per_frame = host_us_sum / count;
    cell.hw_latency_us = hw_count > 0 ? hw_sum / static_cast<double>(hw_count) : 0.0;
}

RunSample to_sample(const bench::PassResult &pass)
{
    RunSample sample;
    sample.fps = pass.fps;
    sample.wall_seconds = pass.wall_seconds;
    sample.frames = pass.frames;
    sample.latency = pass.latency;
    sample.prepare = pass.prepare;
    sample.hw_latency_us = pass.hw_latency_us;
    sample.dropped_samples = pass.dropped_samples;
    sample.usage = pass.usage;
    sample.cpu = pass.cpu;
    sample.fingerprint = pass.fingerprint;
    sample.fingerprints_agree = pass.fingerprints_agree;
    sample.error = pass.error;
    return sample;
}

void collect_warnings(SuiteReport &report)
{
    if (report.before.governor != "performance") {
        report.warnings.push_back(
            "El governor es '" + report.before.governor +
            "'. Con 'performance' la dispersion entre ejecuciones se reduce a la mitad; "
            "sin el, un p99 comparado entre tandas puede ser ruido.");
    }
    if (report.after.throttle.any_now()) {
        report.warnings.push_back(
            "La Pi esta limitada al terminar la tanda. Los ultimos resultados no valen.");
    } else if (report.after.throttle.any_since_boot() &&
               !report.before.throttle.any_since_boot()) {
        report.warnings.push_back("Aparecio limitacion termica durante la tanda.");
    }

    size_t truncated = 0;
    size_t failed_cells = 0;
    bool unstable = false;
    for (const Cell &cell : report.cells) {
        if (cell.ok_runs != cell.runs.size()) {
            ++failed_cells;
        }
        unstable = unstable || !cell.fingerprint_stable;
        for (const RunSample &sample : cell.runs) {
            truncated += sample.dropped_samples;
        }
    }
    if (truncated > 0) {
        report.warnings.push_back(
            std::to_string(truncated) +
            " muestras de latencia no cupieron en el registro; sube --max-samples o los "
            "percentiles solo describiran el principio de cada tanda.");
    }
    if (failed_cells > 0) {
        report.warnings.push_back(std::to_string(failed_cells) +
                                  " celdas tuvieron alguna ejecucion con error.");
    }
    if (unstable) {
        report.warnings.push_back(
            "Alguna celda produjo huellas de salida distintas entre repeticiones o entre "
            "slots. Con la misma entrada eso no deberia ocurrir.");
    }
}

} // namespace

bool SuiteReport::has_errors() const
{
    return std::any_of(cells.begin(), cells.end(),
                       [](const Cell &cell) { return cell.ok_runs != cell.runs.size(); });
}

bool run(const SuiteOptions &options, SuiteReport &report, std::string &fatal_error,
         std::ostream *progress)
{
    report.generated_at_utc = bench::utc_timestamp();
    report.version = P5HRT_VERSION;
    report.git_commit = P5HRT_GIT_COMMIT;
    report.build_type = P5HRT_BUILD_TYPE;
    report.hailort_version = P5HRT_HAILORT_BUILD_VERSION;
    report.options = options;

    if (options.affinity_cpu >= 0 && !bench::pin_to_cpu(options.affinity_cpu, fatal_error)) {
        return false;
    }

    size_t max_slots = 1;
    for (const size_t depth : options.in_flight) {
        max_slots = std::max(max_slots, depth);
    }

    SessionOptions session_options;
    session_options.hef_path = options.hef_path;
    session_options.device_id = options.device_id;
    session_options.batch_size = options.batch_size;
    session_options.slots = max_slots;
    session_options.measure_hw_latency = options.measure_hw_latency;

    std::unique_ptr<HefSession> session = HefSession::create(session_options, fatal_error);
    if (!session) {
        return false;
    }
    session->prepare_buffers(options.seed);

    report.model = bench::describe_model(*session, options.hef_path);
    bench::Runner runner(*session);
    report.before = bench::snapshot_host();

    // Cada modo, profundidad y coste de preprocesamiento es una celda. El
    // preprocesamiento es el bucle exterior para no reconstruirlo por
    // profundidad y para restaurar las entradas una sola vez por nivel.
    for (const size_t passes : options.preprocess_passes) {
        bench::ScalarPreprocessor preprocessor(passes);
        runner.set_preprocessor(passes > 0 ? &preprocessor : nullptr);

        std::vector<std::pair<bench::Mode, size_t>> configurations;
        if (options.include_sync) {
            configurations.emplace_back(bench::Mode::Sync, 1);
        }
        for (const size_t depth : options.in_flight) {
            configurations.emplace_back(bench::Mode::Async, depth);
        }

        for (const auto &[mode, depth] : configurations) {
            Cell cell;
            cell.mode = mode == bench::Mode::Sync ? "sync" : "async";
            cell.depth = mode == bench::Mode::Sync ? 1 : depth;
            cell.preprocess_passes = passes;

            for (size_t repetition = 0; repetition < options.repeat; ++repetition) {
                // Cada repeticion parte de las entradas originales para que el
                // preprocesamiento no acumule transformaciones entre tandas.
                runner.restore_inputs();

                bench::PassOptions pass;
                pass.mode = mode;
                pass.depth = depth;
                pass.timeout_ms = options.timeout_ms;
                pass.max_samples = options.max_samples;
                pass.burst_frames = options.burst_frames;
                pass.burst_gap_us = options.burst_gap_us;

                if (options.warmup_frames > 0) {
                    pass.frame_target = options.warmup_frames;
                    const bench::PassResult warmup = runner.run(pass, false);
                    if (warmup.error) {
                        RunSample sample;
                        sample.error = "calentamiento: " + *warmup.error;
                        cell.runs.push_back(std::move(sample));
                        continue;
                    }
                }

                pass.frame_target = options.frames;
                pass.duration_seconds = options.duration_seconds;
                cell.runs.push_back(to_sample(runner.run(pass, true)));
            }

            summarize(cell);
            if (progress != nullptr) {
                *progress << "  " << cell.mode << " vuelo=" << cell.depth
                          << " prep=" << cell.preprocess_passes << "  " << cell.ok_runs << "/"
                          << cell.runs.size() << " ok, " << static_cast<int>(cell.fps.mean)
                          << " fps\n";
                progress->flush();
            }
            report.cells.push_back(std::move(cell));
        }
    }

    report.after = bench::snapshot_host();
    collect_warnings(report);
    return true;
}

} // namespace p5hrt::suite
