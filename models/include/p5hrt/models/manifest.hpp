#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

// Registro de modelos de MVP 3.
//
// Cada modelo se describe con un manifiesto: un fichero de texto clave = valor
// que declara qué es el modelo, qué forma tiene, cómo se cuantiza, cómo se
// planifica y qué checksum debe tener su HEF. El daemon carga los manifiestos de
// un directorio y valida cada HEF contra su checksum antes de usarlo.
//
// Parseo, validación y checksum son lógica pura: no tocan el Hailo. Inspeccionar
// el HEF en sí (formas reales) es trabajo de la herramienta p5hrt-model, que sí
// enlaza con HailoRT pero tampoco necesita el dispositivo.
namespace p5hrt::models {

struct Manifest {
    // Obligatorios.
    std::string id;           // identificador único
    std::string hef;          // ruta al HEF, relativa al manifiesto o absoluta
    std::string architecture; // HAILO8L | HAILO8

    // Descripción, con valores por defecto razonables.
    std::string version = "0.0.0";
    uint32_t input_height = 0;
    uint32_t input_width = 0;
    uint32_t input_features = 0;
    uint64_t input_bytes = 0;
    uint64_t output_bytes = 0;
    std::string input_format; // p.ej. "UINT8 NHWC"

    // Cuantización esperada de la entrada.
    float qp_scale = 1.0F;
    float qp_zp = 0.0F;

    // Planificación.
    uint32_t max_queue_depth = 8;
    uint32_t batch_size = 1;
    uint8_t default_priority = 5;
    uint64_t recommended_deadline_ns = 0; // 0 = sin plazo
    // Scheduler de HailoRT (multimodelo). Protege el path latency-critico frente a
    // modelos de fondo en la VDevice compartida: prioridad 0..31 (NORMAL=16; a
    // mayor, antes lo despacha el round-robin), threshold = frames a batchear antes
    // de despachar (amortiza el context-switch; 1 = despacha ya).
    uint8_t scheduler_priority = 16;
    uint32_t scheduler_threshold = 0;
    uint32_t scheduler_timeout_ms = 0;

    // Integridad: FNV-1a de 64 bits del HEF. 0 = sin comprobar.
    uint64_t checksum = 0;

    bool architecture_supported() const;
};

// Resuelve la ruta del HEF: si `hef` es relativa, contra el directorio del
// manifiesto.
std::filesystem::path resolve_hef_path(const Manifest &manifest,
                                       const std::filesystem::path &manifest_path);

// Calcula el checksum FNV-1a de un fichero. nullopt si no se puede leer.
std::optional<uint64_t> file_checksum(const std::filesystem::path &path);

// Parsea el texto de un manifiesto. Devuelve false y rellena `error` si falta un
// campo obligatorio o una línea está mal formada. Las claves desconocidas se
// ignoran (compatibilidad hacia delante), pero se listan en `warnings`.
bool parse_manifest(const std::string &text, Manifest &out, std::string &error,
                    std::vector<std::string> &warnings);

bool load_manifest_file(const std::filesystem::path &path, Manifest &out, std::string &error,
                        std::vector<std::string> &warnings);

// Comprueba que el HEF referenciado existe y su checksum coincide con el
// declarado. Si el manifiesto no declara checksum (0), solo comprueba que el
// fichero existe.
bool verify_hef(const Manifest &manifest, const std::filesystem::path &manifest_path,
                std::string &error);

// Conjunto de modelos cargados de un directorio de manifiestos.
class Registry {
public:
    // Carga todos los ficheros *.manifest de un directorio. Un manifiesto que no
    // parsea o cuyo id se repite es un error acumulado en `errors`; los demás se
    // cargan igual, para que un manifiesto roto no tumbe al resto.
    bool load_directory(const std::filesystem::path &directory, std::vector<std::string> &errors);

    bool add(const Manifest &manifest, const std::filesystem::path &source, std::string &error);

    const Manifest *find(const std::string &id) const;
    std::filesystem::path manifest_path(const std::string &id) const;
    std::vector<std::string> ids() const;
    size_t size() const { return manifests_.size(); }

private:
    std::map<std::string, Manifest> manifests_;
    std::map<std::string, std::filesystem::path> sources_;
};

} // namespace p5hrt::models
