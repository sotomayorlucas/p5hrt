#include "p5hrt/models/manifest.hpp"

#include "p5hrt/sysread.hpp"
#include "p5hrt/tensor_hash.hpp"

#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace p5hrt::models {

namespace fs = std::filesystem;

namespace {

bool parse_u64(std::string_view text, uint64_t &out)
{
    text = sysread::trim(text);
    int base = 10;
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        text.remove_prefix(2);
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), out, base);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool parse_float(std::string_view text, float &out)
{
    try {
        out = std::stof(std::string(sysread::trim(text)));
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

// "64x16x1" -> (64, 16, 1)
bool parse_shape(std::string_view text, uint32_t &h, uint32_t &w, uint32_t &f)
{
    std::array<uint32_t, 3> dims{0, 0, 0};
    size_t index = 0;
    size_t start = 0;
    text = sysread::trim(text);
    while (index < 3) {
        const size_t x = text.find('x', start);
        const std::string_view part =
            text.substr(start, x == std::string_view::npos ? std::string_view::npos : x - start);
        uint64_t value = 0;
        if (!parse_u64(part, value)) {
            return false;
        }
        dims[index++] = static_cast<uint32_t>(value);
        if (x == std::string_view::npos) {
            break;
        }
        start = x + 1;
    }
    if (index != 3) {
        return false;
    }
    h = dims[0];
    w = dims[1];
    f = dims[2];
    return true;
}

} // namespace

bool Manifest::architecture_supported() const
{
    return architecture == "HAILO8L" || architecture == "HAILO8";
}

fs::path resolve_hef_path(const Manifest &manifest, const fs::path &manifest_path)
{
    const fs::path hef(manifest.hef);
    if (hef.is_absolute()) {
        return hef;
    }
    return manifest_path.parent_path() / hef;
}

std::optional<uint64_t> file_checksum(const fs::path &path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return std::nullopt;
    }
    uint64_t hash = kFnvOffsetBasis;
    std::array<char, 65536> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = input.gcount();
        if (got > 0) {
            hash = fnv1a(reinterpret_cast<const uint8_t *>(buffer.data()),
                         static_cast<size_t>(got), hash);
        }
    }
    if (input.bad()) {
        return std::nullopt;
    }
    return hash;
}

bool parse_manifest(const std::string &text, Manifest &out, std::string &error,
                    std::vector<std::string> &warnings)
{
    out = Manifest{};
    std::istringstream stream(text);
    std::string line;
    int line_number = 0;

    while (std::getline(stream, line)) {
        ++line_number;
        const std::string_view trimmed = sysread::trim(line);
        if (trimmed.empty() || trimmed.front() == '#') {
            continue;
        }
        const size_t equals = trimmed.find('=');
        if (equals == std::string_view::npos) {
            error = "linea " + std::to_string(line_number) + " sin '=': " + std::string(trimmed);
            return false;
        }
        const std::string_view key = sysread::trim(trimmed.substr(0, equals));
        const std::string_view value = sysread::trim(trimmed.substr(equals + 1));

        bool ok = true;
        if (key == "id") {
            out.id = value;
        } else if (key == "hef") {
            out.hef = value;
        } else if (key == "architecture") {
            out.architecture = value;
        } else if (key == "version") {
            out.version = value;
        } else if (key == "input_shape") {
            ok = parse_shape(value, out.input_height, out.input_width, out.input_features);
        } else if (key == "input_format") {
            out.input_format = value;
        } else if (key == "input_bytes") {
            ok = parse_u64(value, out.input_bytes);
        } else if (key == "output_bytes") {
            ok = parse_u64(value, out.output_bytes);
        } else if (key == "qp_scale") {
            ok = parse_float(value, out.qp_scale);
        } else if (key == "qp_zp") {
            ok = parse_float(value, out.qp_zp);
        } else if (key == "max_queue_depth") {
            uint64_t v = 0;
            ok = parse_u64(value, v);
            out.max_queue_depth = static_cast<uint32_t>(v);
        } else if (key == "batch_size") {
            uint64_t v = 0;
            ok = parse_u64(value, v);
            out.batch_size = static_cast<uint32_t>(v);
        } else if (key == "default_priority") {
            uint64_t v = 0;
            ok = parse_u64(value, v) && v <= 255;
            out.default_priority = static_cast<uint8_t>(v);
        } else if (key == "recommended_deadline_ms") {
            uint64_t ms = 0;
            ok = parse_u64(value, ms);
            out.recommended_deadline_ns = ms * 1'000'000ULL;
        } else if (key == "scheduler_priority") {
            uint64_t v = 0;
            ok = parse_u64(value, v) && v <= 31; // HAILO_SCHEDULER_PRIORITY_MAX
            out.scheduler_priority = static_cast<uint8_t>(v);
        } else if (key == "scheduler_threshold") {
            uint64_t v = 0;
            ok = parse_u64(value, v);
            out.scheduler_threshold = static_cast<uint32_t>(v);
        } else if (key == "scheduler_timeout_ms") {
            uint64_t v = 0;
            ok = parse_u64(value, v);
            out.scheduler_timeout_ms = static_cast<uint32_t>(v);
        } else if (key == "checksum") {
            ok = parse_u64(value, out.checksum);
        } else {
            warnings.push_back("clave desconocida en la linea " + std::to_string(line_number) +
                               ": " + std::string(key));
            continue;
        }

        if (!ok) {
            error = "valor invalido en la linea " + std::to_string(line_number) + " para '" +
                    std::string(key) + "': " + std::string(value);
            return false;
        }
    }

    if (out.id.empty()) {
        error = "falta el campo obligatorio 'id'";
        return false;
    }
    if (out.hef.empty()) {
        error = "falta el campo obligatorio 'hef'";
        return false;
    }
    if (out.architecture.empty()) {
        error = "falta el campo obligatorio 'architecture'";
        return false;
    }
    if (!out.architecture_supported()) {
        error = "arquitectura no soportada: " + out.architecture;
        return false;
    }
    return true;
}

bool load_manifest_file(const fs::path &path, Manifest &out, std::string &error,
                        std::vector<std::string> &warnings)
{
    auto text = sysread::text(path);
    if (!text) {
        error = "no se pudo leer " + path.string();
        return false;
    }
    // sysread::text recorta; se reañade un salto para que el contador de líneas
    // sea correcto en los mensajes de error si el fichero no acababa en salto.
    return parse_manifest(*text + "\n", out, error, warnings);
}

bool verify_hef(const Manifest &manifest, const fs::path &manifest_path, std::string &error)
{
    const fs::path hef = resolve_hef_path(manifest, manifest_path);
    std::error_code ec;
    if (!fs::exists(hef, ec) || ec) {
        error = "el HEF no existe: " + hef.string();
        return false;
    }
    if (manifest.checksum == 0) {
        return true; // sin checksum declarado, solo se exige que exista
    }
    const auto actual = file_checksum(hef);
    if (!actual) {
        error = "no se pudo leer el HEF para el checksum: " + hef.string();
        return false;
    }
    if (*actual != manifest.checksum) {
        char buffer[128];
        std::snprintf(buffer, sizeof(buffer),
                      "checksum no coincide: manifiesto 0x%016llx, HEF 0x%016llx",
                      static_cast<unsigned long long>(manifest.checksum),
                      static_cast<unsigned long long>(*actual));
        error = buffer;
        return false;
    }
    return true;
}

bool Registry::add(const Manifest &manifest, const fs::path &source, std::string &error)
{
    if (manifests_.count(manifest.id) != 0) {
        error = "id de modelo duplicado: " + manifest.id + " (ya cargado de " +
                sources_[manifest.id].string() + ")";
        return false;
    }
    manifests_[manifest.id] = manifest;
    sources_[manifest.id] = source;
    return true;
}

bool Registry::load_directory(const fs::path &directory, std::vector<std::string> &errors)
{
    std::error_code ec;
    fs::directory_iterator iterator(directory, ec);
    if (ec) {
        errors.push_back("no se pudo abrir el directorio: " + directory.string());
        return false;
    }
    const size_t before = manifests_.size();
    for (const fs::directory_entry &entry : iterator) {
        if (entry.path().extension() != ".manifest") {
            continue;
        }
        Manifest manifest;
        std::string error;
        std::vector<std::string> warnings;
        if (!load_manifest_file(entry.path(), manifest, error, warnings)) {
            errors.push_back(entry.path().filename().string() + ": " + error);
            continue;
        }
        if (!add(manifest, entry.path(), error)) {
            errors.push_back(entry.path().filename().string() + ": " + error);
        }
    }
    return manifests_.size() > before || errors.empty();
}

const Manifest *Registry::find(const std::string &id) const
{
    const auto it = manifests_.find(id);
    return it == manifests_.end() ? nullptr : &it->second;
}

fs::path Registry::manifest_path(const std::string &id) const
{
    const auto it = sources_.find(id);
    return it == sources_.end() ? fs::path{} : it->second;
}

std::vector<std::string> Registry::ids() const
{
    std::vector<std::string> result;
    result.reserve(manifests_.size());
    for (const auto &[id, manifest] : manifests_) {
        result.push_back(id);
    }
    return result;
}

} // namespace p5hrt::models
