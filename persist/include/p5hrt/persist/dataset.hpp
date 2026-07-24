#pragma once

#include <cstdint>
#include <memory>
#include <string>

// Conjunto de datos de entrenamiento: ventanas de telemetría etiquetadas,
// guardadas en un fichero append-only. Es el material para entrenar el modelo
// real de Beta 1 (capturar datos domésticos, etiquetar sesiones, entrenar fuera
// de la Pi). A diferencia del registro de eventos -circular, se sobrescribe-,
// aquí nada se pierde: cada ventana capturada se conserva.
//
// Formato: una cabecera de 64 bytes y luego registros de tamaño fijo, cada uno
// una etiqueta (uint32) seguida de window_samples*feature_count floats -la
// ventana en crudo, antes de cuantizar, para que el entrenador normalice como
// quiera-.
namespace p5hrt::persist {

class Dataset {
public:
    ~Dataset();
    Dataset(const Dataset &) = delete;
    Dataset &operator=(const Dataset &) = delete;

    // Abre para añadir, creando el fichero si no existe. Si ya existe, su forma
    // (ventana, features, clases) debe coincidir; si no, es un error -mezclar
    // formas rompería el entrenamiento-. Devuelve nullptr y rellena `error`.
    static std::unique_ptr<Dataset> create_or_append(const std::string &path,
                                                     uint32_t window_samples,
                                                     uint32_t feature_count, uint32_t classes,
                                                     std::string &error);

    // Abre un conjunto existente para leer, descubriendo su forma de la cabecera.
    static std::unique_ptr<Dataset> open_read(const std::string &path, std::string &error);

    uint32_t window_samples() const { return window_samples_; }
    uint32_t feature_count() const { return feature_count_; }
    uint32_t classes() const { return classes_; }
    uint64_t count() const { return count_; }

    // Floats por ventana: window_samples * feature_count.
    uint32_t window_floats() const { return window_samples_ * feature_count_; }

    // Añade una ventana etiquetada. `window` apunta a window_floats() valores.
    // Devuelve false si falla la escritura o si el conjunto es de solo lectura.
    bool append(uint32_t label, const float *window);

    // Lee la ventana `index` (0-basada). `window` recibe window_floats() valores.
    // Devuelve false si el índice está fuera de rango o falla la lectura.
    bool read(uint64_t index, uint32_t &label, float *window) const;

private:
    Dataset() = default;

    uint64_t record_offset(uint64_t index) const;
    bool write_count();

    int fd_ = -1;
    bool read_only_ = false;
    uint32_t window_samples_ = 0;
    uint32_t feature_count_ = 0;
    uint32_t classes_ = 0;
    uint64_t count_ = 0;
    uint64_t record_bytes_ = 0;
    std::string path_;
};

} // namespace p5hrt::persist
