// Pruebas del registro de modelos: parseo, validación, checksum y registro.

#include "p5hrt/models/manifest.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("  FALLO %s:%d  %s\n", __FILE__, __LINE__, #condition);                    \
        }                                                                                          \
    } while (false)

void section(const char *name) { std::printf("\n== %s\n", name); }

using namespace p5hrt::models;
namespace fs = std::filesystem;

const char *kValid = R"(# clasificador de telemetria
id = telemetry-v1
hef = telemetry.hef
architecture = HAILO8L
version = 0.1.0
input_shape = 64x16x1
input_bytes = 1024
output_bytes = 8
input_format = UINT8 NHWC
qp_scale = 0.003921
qp_zp = 0
max_queue_depth = 8
batch_size = 1
default_priority = 5
recommended_deadline_ms = 50
checksum = 0x0123456789abcdef
)";

void test_parse_valid()
{
    section("parseo de un manifiesto valido");
    Manifest m;
    std::string error;
    std::vector<std::string> warnings;
    CHECK(parse_manifest(kValid, m, error, warnings));
    CHECK(m.id == "telemetry-v1");
    CHECK(m.hef == "telemetry.hef");
    CHECK(m.architecture == "HAILO8L");
    CHECK(m.architecture_supported());
    CHECK(m.version == "0.1.0");
    CHECK(m.input_height == 64 && m.input_width == 16 && m.input_features == 1);
    CHECK(m.input_bytes == 1024);
    CHECK(m.output_bytes == 8);
    CHECK(m.input_format == "UINT8 NHWC");
    CHECK(m.qp_scale > 0.0039F && m.qp_scale < 0.0040F);
    CHECK(m.max_queue_depth == 8);
    CHECK(m.batch_size == 1);
    CHECK(m.default_priority == 5);
    CHECK(m.recommended_deadline_ns == 50'000'000ULL);
    CHECK(m.checksum == 0x0123456789abcdefULL);
    CHECK(warnings.empty());
}

void test_missing_required()
{
    section("faltan campos obligatorios");
    Manifest m;
    std::string error;
    std::vector<std::string> warnings;
    CHECK(!parse_manifest("hef = x.hef\narchitecture = HAILO8L\n", m, error, warnings));
    CHECK(error.find("id") != std::string::npos);

    CHECK(!parse_manifest("id = a\narchitecture = HAILO8L\n", m, error, warnings));
    CHECK(error.find("hef") != std::string::npos);

    CHECK(!parse_manifest("id = a\nhef = x.hef\n", m, error, warnings));
    CHECK(error.find("architecture") != std::string::npos);
}

void test_bad_values()
{
    section("valores invalidos");
    Manifest m;
    std::string error;
    std::vector<std::string> warnings;
    // Arquitectura no soportada.
    CHECK(!parse_manifest("id=a\nhef=x\narchitecture=HAILO15\n", m, error, warnings));
    CHECK(error.find("no soportada") != std::string::npos);
    // Forma mal formada.
    CHECK(!parse_manifest("id=a\nhef=x\narchitecture=HAILO8L\ninput_shape=64x16\n", m, error,
                          warnings));
    // Línea sin '='.
    CHECK(!parse_manifest("id=a\nhef=x\narchitecture=HAILO8L\nbasura\n", m, error, warnings));
    CHECK(error.find("sin '='") != std::string::npos);
    // Prioridad fuera de rango.
    CHECK(!parse_manifest("id=a\nhef=x\narchitecture=HAILO8L\ndefault_priority=300\n", m, error,
                          warnings));
}

void test_unknown_key_warns()
{
    section("clave desconocida avisa pero no falla");
    Manifest m;
    std::string error;
    std::vector<std::string> warnings;
    CHECK(parse_manifest("id=a\nhef=x\narchitecture=HAILO8L\nfuture_field=42\n", m, error,
                         warnings));
    CHECK(warnings.size() == 1);
    CHECK(warnings[0].find("future_field") != std::string::npos);
}

void test_checksum_roundtrip()
{
    section("checksum de fichero y verificacion");
    const fs::path dir = fs::temp_directory_path() / "p5hrt-manifest-test";
    fs::create_directories(dir);
    const fs::path hef = dir / "model.hef";
    {
        std::ofstream out(hef, std::ios::binary);
        out << "contenido de prueba del HEF, no es un HEF real";
    }

    const auto sum = file_checksum(hef);
    CHECK(sum.has_value());
    CHECK(*sum != 0);
    // El mismo contenido da el mismo checksum.
    CHECK(file_checksum(hef) == sum);

    // Manifiesto con el checksum correcto -> verifica.
    Manifest m;
    m.id = "m";
    m.hef = "model.hef";
    m.architecture = "HAILO8L";
    m.checksum = *sum;
    const fs::path manifest_path = dir / "model.manifest";
    std::string error;
    CHECK(verify_hef(m, manifest_path, error));

    // Checksum incorrecto -> falla con mensaje claro.
    m.checksum = *sum ^ 0xFFFFULL;
    CHECK(!verify_hef(m, manifest_path, error));
    CHECK(error.find("no coincide") != std::string::npos);

    // Sin checksum declarado -> solo exige que el fichero exista.
    m.checksum = 0;
    CHECK(verify_hef(m, manifest_path, error));

    // HEF inexistente.
    m.hef = "no-existe.hef";
    CHECK(!verify_hef(m, manifest_path, error));
    CHECK(error.find("no existe") != std::string::npos);

    fs::remove_all(dir);
}

void test_registry()
{
    section("registro: carga de directorio y duplicados");
    const fs::path dir = fs::temp_directory_path() / "p5hrt-registry-test";
    fs::create_directories(dir);
    auto write = [&](const std::string &name, const std::string &content) {
        std::ofstream out(dir / name);
        out << content;
    };
    write("a.manifest", "id=alpha\nhef=a.hef\narchitecture=HAILO8L\n");
    write("b.manifest", "id=beta\nhef=b.hef\narchitecture=HAILO8\n");
    write("dup.manifest", "id=alpha\nhef=c.hef\narchitecture=HAILO8L\n"); // id duplicado
    write("broken.manifest", "id=gamma\n");                              // falta hef y arch
    write("ignored.txt", "id=delta\nhef=d.hef\narchitecture=HAILO8L\n"); // no es .manifest

    Registry registry;
    std::vector<std::string> errors;
    registry.load_directory(dir, errors);

    // alpha y beta cargan; dup y broken dan error; ignored.txt se ignora.
    CHECK(registry.size() == 2);
    CHECK(registry.find("alpha") != nullptr);
    CHECK(registry.find("beta") != nullptr);
    CHECK(registry.find("delta") == nullptr);
    CHECK(errors.size() == 2);
    std::printf("  cargados=%zu errores=%zu\n", registry.size(), errors.size());

    const Manifest *beta = registry.find("beta");
    CHECK(beta != nullptr && beta->architecture == "HAILO8");
    CHECK(registry.manifest_path("beta").filename() == "b.manifest");

    fs::remove_all(dir);
}

} // namespace

int main()
{
    test_parse_valid();
    test_missing_required();
    test_bad_values();
    test_unknown_key_warns();
    test_checksum_roundtrip();
    test_registry();

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
