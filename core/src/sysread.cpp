#include "p5hrt/sysread.hpp"

#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace p5hrt::sysread {

namespace {

constexpr std::string_view kWhitespace = " \t\n\r\f\v";

} // namespace

std::string_view trim(std::string_view text)
{
    const size_t first = text.find_first_not_of(kWhitespace);
    if (first == std::string_view::npos) {
        return {};
    }
    const size_t last = text.find_last_not_of(kWhitespace);
    return text.substr(first, last - first + 1);
}

std::optional<std::string> text(const std::filesystem::path &path)
{
    // Los ficheros de /proc y /sys informan tamano 0, asi que hay que leerlos
    // en streaming en lugar de reservar por file_size().
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return std::nullopt;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    if (input.bad()) {
        return std::nullopt;
    }
    return std::string(trim(buffer.str()));
}

std::optional<std::string> device_tree_string(const std::filesystem::path &path)
{
    auto raw = text(path);
    if (!raw) {
        return std::nullopt;
    }
    const size_t nul = raw->find('\0');
    if (nul != std::string::npos) {
        raw->resize(nul);
    }
    return std::string(trim(*raw));
}

std::optional<int64_t> integer(const std::filesystem::path &path)
{
    auto raw = text(path);
    if (!raw || raw->empty()) {
        return std::nullopt;
    }
    int64_t value = 0;
    const char *begin = raw->data();
    const char *end = begin + raw->size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{}) {
        return std::nullopt;
    }
    return value;
}

std::optional<double> real(const std::filesystem::path &path)
{
    auto raw = text(path);
    if (!raw || raw->empty()) {
        return std::nullopt;
    }
    try {
        return std::stod(*raw);
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

std::vector<std::string> lines(const std::filesystem::path &path)
{
    std::vector<std::string> result;
    std::ifstream input(path);
    if (!input) {
        return result;
    }
    std::string line;
    while (std::getline(input, line)) {
        result.push_back(line);
    }
    return result;
}

std::optional<std::string> key_value(const std::filesystem::path &path, std::string_view key,
                                     char separator)
{
    for (const std::string &line : lines(path)) {
        const size_t position = line.find(separator);
        if (position == std::string::npos) {
            continue;
        }
        if (trim(std::string_view(line).substr(0, position)) != key) {
            continue;
        }
        std::string_view value = trim(std::string_view(line).substr(position + 1));
        // os-release entrecomilla los valores; meminfo no.
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        return std::string(value);
    }
    return std::nullopt;
}

std::optional<std::string> command_output(const std::string &command)
{
    // 2>/dev/null: la ausencia del comando debe verse como un dato faltante,
    // no como ruido en la salida del informe.
    FILE *pipe = ::popen((command + " 2>/dev/null").c_str(), "r");
    if (pipe == nullptr) {
        return std::nullopt;
    }
    std::string output;
    std::array<char, 512> chunk{};
    while (std::fgets(chunk.data(), static_cast<int>(chunk.size()), pipe) != nullptr) {
        output += chunk.data();
    }
    const int status = ::pclose(pipe);
    if (status != 0) {
        return std::nullopt;
    }
    std::string trimmed(trim(output));
    if (trimmed.empty()) {
        return std::nullopt;
    }
    return trimmed;
}

} // namespace p5hrt::sysread
