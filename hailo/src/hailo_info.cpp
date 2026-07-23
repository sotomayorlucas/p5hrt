#include "p5hrt/hailo_info.hpp"

#include "p5hrt/sysread.hpp"

#include <hailo/hailort.h>
#include <hailo/hailort.hpp>
#include <hailo/hailort_common.hpp>

#include <algorithm>
#include <array>
#include <cstdio>

namespace p5hrt {

namespace {

namespace fs = std::filesystem;

std::string hex_bytes(const uint8_t *data, size_t length)
{
    std::string result;
    result.reserve(length * 2);
    char pair[3];
    for (size_t i = 0; i < length; ++i) {
        std::snprintf(pair, sizeof(pair), "%02x", data[i]);
        result += pair;
    }
    return result;
}

// Los campos de texto de hailo_device_identity_t traen su longitud aparte y no
// estan garantizados como terminados en nulo.
std::string bounded_string(const char *data, uint8_t length, size_t capacity)
{
    const size_t size = std::min(static_cast<size_t>(length), capacity);
    // La longitud que informa el firmware es la del campo, no la del texto:
    // el resto viene relleno con nulos que hay que descartar.
    std::string_view field(data, size);
    const size_t nul = field.find('\0');
    if (nul != std::string_view::npos) {
        field = field.substr(0, nul);
    }
    return std::string(sysread::trim(field));
}

const char *boot_source_name(hailo_device_boot_source_t source)
{
    switch (source) {
    case HAILO_DEVICE_BOOT_SOURCE_PCIE:
        return "pcie";
    case HAILO_DEVICE_BOOT_SOURCE_FLASH:
        return "flash";
    case HAILO_DEVICE_BOOT_SOURCE_INVALID:
    default:
        return "invalid";
    }
}

std::string status_text(hailo_status status)
{
    return std::to_string(static_cast<int>(status));
}

void fill_identity(HailoDeviceInfo &info, hailort::Device &device)
{
    auto identity = device.identify();
    if (identity) {
        info.board_name = bounded_string(identity->board_name, identity->board_name_length,
                                         HAILO_MAX_BOARD_NAME_LENGTH);
        info.serial_number = bounded_string(identity->serial_number, identity->serial_number_length,
                                            HAILO_MAX_SERIAL_NUMBER_LENGTH);
        info.part_number = bounded_string(identity->part_number, identity->part_number_length,
                                          HAILO_MAX_PART_NUMBER_LENGTH);
        info.product_name = bounded_string(identity->product_name, identity->product_name_length,
                                           HAILO_MAX_PRODUCT_NAME_LENGTH);
        info.architecture =
            hailort::HailoRTCommon::get_device_arch_str(identity->device_architecture);
        info.protocol_version = identity->protocol_version;
        info.logger_version = identity->logger_version;

        FirmwareVersion firmware;
        firmware.major = identity->fw_version.major;
        firmware.minor = identity->fw_version.minor;
        firmware.revision = identity->fw_version.revision;
        firmware.is_release = identity->is_release;
        firmware.extended_context_switch_buffer = identity->extended_context_switch_buffer;
        info.firmware = firmware;
    } else {
        info.error = "identify() fallo con status " + status_text(identity.status());
    }

    auto extended = device.get_extended_device_information();
    if (extended) {
        info.nnc_clock_rate_hz = extended->neural_network_core_clock_rate;
        info.boot_source = boot_source_name(extended->boot_source);
        info.lcs = extended->lcs;
        info.soc_id = hex_bytes(extended->soc_id, HAILO_SOC_ID_LENGTH);
    }

    auto temperature = device.get_chip_temperature();
    if (temperature) {
        info.ts0_celsius = temperature->ts0_temperature;
        info.ts1_celsius = temperature->ts1_temperature;
    }

    // El Hailo-8L no implementa las estadisticas de salud; llamar de todos
    // modos solo consigue que HailoRT escriba un error en la consola.
    if (info.architecture && *info.architecture != "HAILO8L") {
        auto health = device.query_health_stats();
        if (health) {
            info.on_die_voltage = health->on_die_voltage;
        }
    }
}

std::vector<std::string> list_device_nodes()
{
    std::vector<std::string> nodes;
    std::error_code error;
    fs::directory_iterator iterator("/dev", error);
    if (error) {
        return nodes;
    }
    for (const fs::directory_entry &entry : iterator) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("hailo", 0) == 0) {
            nodes.push_back(entry.path().string());
        }
    }
    std::sort(nodes.begin(), nodes.end());
    return nodes;
}

HefStreamInfo describe_vstream(const hailo_vstream_info_t &vstream)
{
    HefStreamInfo stream;
    stream.name = vstream.name;
    stream.network_name = vstream.network_name;
    stream.format_type = hailort::HailoRTCommon::get_format_type_str(vstream.format.type);
    stream.format_order = hailort::HailoRTCommon::get_format_order_str(vstream.format.order);
    stream.is_nms = hailort::HailoRTCommon::is_nms(vstream);
    if (!stream.is_nms) {
        stream.height = vstream.shape.height;
        stream.width = vstream.shape.width;
        stream.features = vstream.shape.features;
    }
    stream.frame_size_bytes = hailort::HailoRTCommon::get_frame_size(vstream, vstream.format);
    stream.qp_zp = vstream.quant_info.qp_zp;
    stream.qp_scale = vstream.quant_info.qp_scale;
    return stream;
}

void inspect_hef(HefInfo &info)
{
    auto hef = hailort::Hef::create(info.path);
    if (!hef) {
        info.error = "Hef::create fallo con status " + status_text(hef.status());
        return;
    }

    auto groups = hef->get_network_groups_infos();
    if (groups) {
        for (const hailo_network_group_info_t &group : *groups) {
            info.network_groups.emplace_back(group.name);
            info.multi_context = info.multi_context || group.is_multi_context;
        }
    }

    auto inputs = hef->get_input_vstream_infos();
    if (inputs) {
        for (const hailo_vstream_info_t &vstream : *inputs) {
            info.inputs.push_back(describe_vstream(vstream));
        }
    }
    auto outputs = hef->get_output_vstream_infos();
    if (outputs) {
        for (const hailo_vstream_info_t &vstream : *outputs) {
            info.outputs.push_back(describe_vstream(vstream));
        }
    }
}

} // namespace

std::string FirmwareVersion::to_string() const
{
    std::string version = std::to_string(major) + "." + std::to_string(minor) + "." +
                          std::to_string(revision);
    version += is_release ? " (release" : " (develop";
    if (extended_context_switch_buffer) {
        version += ", extended context switch buffer";
    }
    version += ")";
    return version;
}

HailoStackInfo probe_hailo(bool open_devices)
{
    HailoStackInfo stack;

    hailo_version_t version{};
    if (hailo_get_library_version(&version) == HAILO_SUCCESS) {
        stack.library_version = std::to_string(version.major) + "." +
                                std::to_string(version.minor) + "." +
                                std::to_string(version.revision);
    } else {
        stack.library_version = "desconocida";
    }

    stack.driver_version = sysread::text("/sys/module/hailo_pci/version");
    stack.device_nodes = list_device_nodes();

    auto scanned = hailort::Device::scan();
    if (!scanned) {
        stack.scan_error = "Device::scan() fallo con status " + status_text(scanned.status());
        return stack;
    }
    stack.scanned_ids = *scanned;

    for (const std::string &device_id : stack.scanned_ids) {
        HailoDeviceInfo info;
        info.device_id = device_id;
        if (!open_devices) {
            stack.devices.push_back(std::move(info));
            continue;
        }
        auto device = hailort::Device::create(device_id);
        if (!device) {
            // Lo mas habitual es que otro proceso ya tenga el dispositivo.
            info.error = "Device::create fallo con status " + status_text(device.status());
        } else {
            fill_identity(info, *device.value());
        }
        stack.devices.push_back(std::move(info));
    }
    return stack;
}

std::vector<fs::path> default_hef_search_paths()
{
    return {
        "/usr/share/hailo-models",
        "/usr/local/share/hailo-models",
        "models",
    };
}

std::vector<HefInfo> scan_hefs(const std::vector<fs::path> &roots, bool deep)
{
    std::vector<HefInfo> found;
    for (const fs::path &root : roots) {
        std::error_code error;
        if (!fs::exists(root, error) || error) {
            continue;
        }
        fs::recursive_directory_iterator iterator(root, fs::directory_options::skip_permission_denied,
                                                  error);
        if (error) {
            continue;
        }
        for (const fs::directory_entry &entry : iterator) {
            if (!entry.is_regular_file(error) || error) {
                continue;
            }
            if (entry.path().extension() != ".hef") {
                continue;
            }
            HefInfo info;
            info.path = entry.path().string();
            info.size_bytes = entry.file_size(error);
            if (error) {
                info.size_bytes = 0;
            }
            if (deep) {
                inspect_hef(info);
            }
            found.push_back(std::move(info));
        }
    }
    std::sort(found.begin(), found.end(),
              [](const HefInfo &a, const HefInfo &b) { return a.path < b.path; });
    return found;
}

} // namespace p5hrt
