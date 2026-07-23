#pragma once

#include <concepts>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string_view>
#include <vector>

namespace p5hrt {

// Escritor JSON minimo y sin dependencias.
//
// Sirve para informes de diagnostico y lineas base de benchmark, donde el
// formato debe ser estable y legible por maquina. Nunca se usa en el camino
// de inferencia: asigna memoria y escribe a un ostream.
//
// El escritor no valida la estructura mas alla de lo imprescindible; abrir y
// cerrar contenedores de forma desequilibrada produce JSON invalido.
class JsonWriter {
public:
    explicit JsonWriter(std::ostream &out, bool pretty = true);

    // Contenedores. `key` se ignora en el nivel raiz y dentro de un array.
    void begin_object(std::string_view key = {});
    void end_object();
    void begin_array(std::string_view key = {});
    void end_array();

    // Miembros de objeto.
    void member(std::string_view key, std::string_view value);
    void member(std::string_view key, const char *value);
    void member(std::string_view key, bool value);
    void member_null(std::string_view key);

    template <std::integral T>
        requires(!std::same_as<T, bool>)
    void member(std::string_view key, T value)
    {
        if constexpr (std::is_signed_v<T>) {
            member_i64(key, static_cast<int64_t>(value));
        } else {
            member_u64(key, static_cast<uint64_t>(value));
        }
    }

    template <std::floating_point T>
    void member(std::string_view key, T value)
    {
        member_f64(key, static_cast<double>(value));
    }

    // Un opcional vacio se escribe como null, de modo que la forma del
    // documento no dependa de que datos consiguio leer el proceso.
    template <typename T>
    void member(std::string_view key, const std::optional<T> &value)
    {
        if (value) {
            member(key, *value);
        } else {
            member_null(key);
        }
    }

    // Elementos de array.
    void element(std::string_view value);
    void element(const char *value);
    void element(bool value);

    template <std::integral T>
        requires(!std::same_as<T, bool>)
    void element(T value)
    {
        prefix({});
        write_integral(static_cast<int64_t>(value), std::is_signed_v<T>, static_cast<uint64_t>(value));
    }

    template <std::floating_point T>
    void element(T value)
    {
        prefix({});
        write_double(static_cast<double>(value));
    }

    // Termina el documento con un salto de linea.
    void finish();

private:
    struct Frame {
        bool is_object;
        bool has_items;
    };

    void prefix(std::string_view key);
    void newline_indent();
    void write_escaped(std::string_view text);
    void write_integral(int64_t signed_value, bool is_signed, uint64_t unsigned_value);
    void write_double(double value);

    void member_i64(std::string_view key, int64_t value);
    void member_u64(std::string_view key, uint64_t value);
    void member_f64(std::string_view key, double value);

    std::ostream &out_;
    bool pretty_;
    std::vector<Frame> stack_;
};

} // namespace p5hrt
