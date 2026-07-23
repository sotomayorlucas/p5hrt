#include "report.hpp"

#include "p5hrt/json.hpp"

#include <ostream>

namespace p5hrt::probe {

namespace {

const char *severity_name(Severity severity)
{
    switch (severity) {
    case Severity::Error:
        return "error";
    case Severity::Warn:
        return "warn";
    case Severity::Ok:
    default:
        return "ok";
    }
}

void write_streams(JsonWriter &json, std::string_view key, const std::vector<HefStreamInfo> &streams)
{
    json.begin_array(key);
    for (const HefStreamInfo &stream : streams) {
        json.begin_object();
        json.member("name", stream.name);
        json.member("network_name", stream.network_name);
        json.member("format_type", stream.format_type);
        json.member("format_order", stream.format_order);
        json.member("is_nms", stream.is_nms);
        json.member("height", stream.height);
        json.member("width", stream.width);
        json.member("features", stream.features);
        json.member("frame_size_bytes", stream.frame_size_bytes);
        json.member("qp_zp", stream.qp_zp);
        json.member("qp_scale", stream.qp_scale);
        json.end_object();
    }
    json.end_array();
}

} // namespace

void render_json(const Report &report, std::ostream &out)
{
    JsonWriter json(out);
    json.begin_object();
    json.member("schema_version", report.schema_version);
    json.member("generated_at_utc", report.generated_at_utc);

    json.begin_object("build");
    json.member("version", report.build.version);
    json.member("git_commit", report.build.git_commit);
    json.member("build_type", report.build.build_type);
    json.member("compiler", report.build.compiler);
    json.member("hailort_build_version", report.build.hailort_build_version);
    json.end_object();

    json.begin_object("host");
    json.begin_object("os");
    json.member("pretty_name", report.host.os.pretty_name);
    json.member("version_id", report.host.os.version_id);
    json.member("hostname", report.host.os.hostname);
    json.member("kernel_release", report.host.os.kernel_release);
    json.member("kernel_version", report.host.os.kernel_version);
    json.member("machine", report.host.os.machine);
    json.end_object();

    json.begin_object("cpu");
    json.member("board_model", report.host.cpu.board_model);
    json.member("soc", report.host.cpu.soc);
    json.member("part", report.host.cpu.part);
    json.member("features", report.host.cpu.features);
    json.member("online_cores", report.host.cpu.online_cores);
    json.begin_array("cores");
    for (const CpuCoreInfo &core : report.host.cpu.cores) {
        json.begin_object();
        json.member("id", core.id);
        json.member("governor", core.governor);
        json.member("cur_khz", core.cur_khz);
        json.member("min_khz", core.min_khz);
        json.member("max_khz", core.max_khz);
        json.end_object();
    }
    json.end_array();
    json.end_object();

    json.begin_object("memory");
    json.member("total_kb", report.host.memory.total_kb);
    json.member("available_kb", report.host.memory.available_kb);
    json.member("free_kb", report.host.memory.free_kb);
    json.member("swap_total_kb", report.host.memory.swap_total_kb);
    json.member("hugepages_total", report.host.memory.hugepages_total);
    json.member("hugepages_free", report.host.memory.hugepages_free);
    json.member("hugepage_size_kb", report.host.memory.hugepage_size_kb);
    json.member("memlock_limit_bytes", report.host.memory.memlock_limit_bytes);
    json.member("page_size_bytes", report.host.memory.page_size_bytes);
    json.end_object();

    json.begin_array("thermal");
    for (const ThermalZone &zone : report.host.thermal) {
        json.begin_object();
        json.member("type", zone.type);
        json.member("celsius", zone.celsius);
        json.end_object();
    }
    json.end_array();

    json.begin_object("throttle");
    json.member("raw", report.host.throttle.raw);
    json.member("undervoltage_now", report.host.throttle.undervoltage_now);
    json.member("freq_capped_now", report.host.throttle.freq_capped_now);
    json.member("throttled_now", report.host.throttle.throttled_now);
    json.member("soft_temp_limit_now", report.host.throttle.soft_temp_limit_now);
    json.member("undervoltage_since_boot", report.host.throttle.undervoltage_since_boot);
    json.member("freq_capped_since_boot", report.host.throttle.freq_capped_since_boot);
    json.member("throttled_since_boot", report.host.throttle.throttled_since_boot);
    json.member("soft_temp_limit_since_boot", report.host.throttle.soft_temp_limit_since_boot);
    json.end_object();

    json.member("load1", report.host.load1);
    json.member("load5", report.host.load5);
    json.member("load15", report.host.load15);
    json.member("uptime_seconds", report.host.uptime_seconds);
    json.end_object(); // host

    json.begin_array("pcie");
    for (const PcieDeviceInfo &device : report.pcie) {
        json.begin_object();
        json.member("bdf", device.bdf);
        json.member("vendor_id", device.vendor_id);
        json.member("device_id", device.device_id);
        json.member("driver", device.driver);
        json.member("current_link_speed", device.current_link_speed);
        json.member("max_link_speed", device.max_link_speed);
        json.member("current_link_width", device.current_link_width);
        json.member("max_link_width", device.max_link_width);
        json.end_object();
    }
    json.end_array();

    json.begin_object("hailo");
    json.member("library_version", report.hailo.library_version);
    json.member("driver_version", report.hailo.driver_version);
    json.member("scan_error", report.hailo.scan_error);
    json.begin_array("device_nodes");
    for (const std::string &node : report.hailo.device_nodes) {
        json.element(node);
    }
    json.end_array();
    json.begin_array("devices");
    for (const HailoDeviceInfo &device : report.hailo.devices) {
        json.begin_object();
        json.member("device_id", device.device_id);
        json.member("error", device.error);
        json.member("board_name", device.board_name);
        json.member("architecture", device.architecture);
        json.member("serial_number", device.serial_number);
        json.member("part_number", device.part_number);
        json.member("product_name", device.product_name);
        json.member("protocol_version", device.protocol_version);
        json.member("logger_version", device.logger_version);
        if (device.firmware) {
            json.begin_object("firmware");
            json.member("major", device.firmware->major);
            json.member("minor", device.firmware->minor);
            json.member("revision", device.firmware->revision);
            json.member("is_release", device.firmware->is_release);
            json.member("extended_context_switch_buffer",
                        device.firmware->extended_context_switch_buffer);
            json.end_object();
        } else {
            json.member_null("firmware");
        }
        json.member("nnc_clock_rate_hz", device.nnc_clock_rate_hz);
        json.member("boot_source", device.boot_source);
        json.member("lcs", device.lcs);
        json.member("soc_id", device.soc_id);
        json.member("ts0_celsius", device.ts0_celsius);
        json.member("ts1_celsius", device.ts1_celsius);
        json.member("on_die_voltage", device.on_die_voltage);
        json.end_object();
    }
    json.end_array();
    json.end_object(); // hailo

    json.begin_array("hefs");
    for (const HefInfo &hef : report.hefs) {
        json.begin_object();
        json.member("path", hef.path);
        json.member("size_bytes", hef.size_bytes);
        json.member("error", hef.error);
        json.member("multi_context", hef.multi_context);
        json.begin_array("network_groups");
        for (const std::string &group : hef.network_groups) {
            json.element(group);
        }
        json.end_array();
        write_streams(json, "inputs", hef.inputs);
        write_streams(json, "outputs", hef.outputs);
        json.end_object();
    }
    json.end_array();

    json.begin_array("packages");
    for (const PackageInfo &package : report.packages) {
        json.begin_object();
        json.member("name", package.name);
        json.member("version", package.version);
        json.end_object();
    }
    json.end_array();

    json.begin_array("boot_config_pcie");
    for (const std::string &entry : report.boot_config_pcie) {
        json.element(entry);
    }
    json.end_array();

    json.begin_array("findings");
    for (const Finding &finding : report.findings) {
        json.begin_object();
        json.member("severity", severity_name(finding.severity));
        json.member("code", finding.code);
        json.member("message", finding.message);
        json.end_object();
    }
    json.end_array();

    json.end_object();
    json.finish();
}

} // namespace p5hrt::probe
