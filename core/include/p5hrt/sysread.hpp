#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Lectura de /proc, /sys y /proc/device-tree.
//
// Todo devuelve std::optional: un fichero ausente es un dato del entorno, no
// un error del programa. p5hrt-probe debe poder informar sobre una Raspberry
// mal configurada en lugar de abortar al primer hueco.
namespace p5hrt::sysread {

std::string_view trim(std::string_view text);

// Contenido completo del fichero, sin espacios ni saltos al principio o al final.
std::optional<std::string> text(const std::filesystem::path &path);

// Igual que text(), pero corta en el primer byte nulo. Las propiedades de
// /proc/device-tree son cadenas terminadas en nulo dentro del fichero.
std::optional<std::string> device_tree_string(const std::filesystem::path &path);

std::optional<int64_t> integer(const std::filesystem::path &path);
std::optional<double> real(const std::filesystem::path &path);
std::vector<std::string> lines(const std::filesystem::path &path);

// Primer valor de un fichero tipo clave-valor (/proc/meminfo, /etc/os-release).
// `separator` es ':' para meminfo y '=' para os-release.
std::optional<std::string> key_value(const std::filesystem::path &path, std::string_view key,
                                     char separator);

// Salida de un comando externo. Solo para herramientas de diagnostico
// (vcgencmd, dpkg-query): jamas en el camino de inferencia.
std::optional<std::string> command_output(const std::string &command);

} // namespace p5hrt::sysread
