#pragma once

#include "p5hrt/hailo_info.hpp"
#include "p5hrt/hostinfo.hpp"

#include <filesystem>
#include <iosfwd>
#include <string>
#include <vector>

namespace p5hrt::probe {

struct BuildInfo {
    std::string version;
    std::string git_commit;
    std::string build_type;
    std::string compiler;
    std::string hailort_build_version;
};

struct PackageInfo {
    std::string name;
    std::string version;
};

enum class Severity { Ok, Warn, Error };

// Un hallazgo es una comprobacion del criterio de salida de la Etapa 0
// evaluada contra la maquina real, no un mensaje de registro.
struct Finding {
    Severity severity = Severity::Ok;
    std::string code;
    std::string message;
};

struct Options {
    bool json = false;
    bool open_devices = true;
    bool inspect_hefs = true;
    std::vector<std::filesystem::path> hef_roots;
    std::string output_path;
};

struct Report {
    // Se incrementa cuando cambia la forma del JSON, para que las lineas base
    // antiguas sigan siendo interpretables.
    int schema_version = 1;
    std::string generated_at_utc;
    BuildInfo build;
    HostInfo host;
    std::vector<PcieDeviceInfo> pcie;
    HailoStackInfo hailo;
    std::vector<HefInfo> hefs;
    std::vector<PackageInfo> packages;
    std::vector<std::string> boot_config_pcie;
    std::vector<Finding> findings;

    bool has_errors() const;
};

Report collect(const Options &options);

void render_text(const Report &report, std::ostream &out);
void render_json(const Report &report, std::ostream &out);

} // namespace p5hrt::probe
