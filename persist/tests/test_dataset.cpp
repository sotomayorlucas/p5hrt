// Pruebas del conjunto de datos de entrenamiento.
//
// Ida y vuelta de ventanas etiquetadas, continuación al reabrir (append), y
// rechazo de una forma incompatible. Los datos se generan de forma determinista
// a partir del índice para poder verificarlos.

#include "p5hrt/persist/dataset.hpp"

#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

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

using namespace p5hrt::persist;
namespace fs = std::filesystem;

constexpr uint32_t kW = 64;
constexpr uint32_t kF = 16;
constexpr uint32_t kClasses = 8;

std::string temp_path(const char *tag)
{
    fs::path p = fs::temp_directory_path();
    p /= std::string("p5hrt-dataset-") + tag + "-" + std::to_string(::getpid()) + ".p5ds";
    return p.string();
}

void fill_window(uint64_t index, std::vector<float> &w)
{
    for (uint32_t i = 0; i < kW * kF; ++i) {
        w[i] = static_cast<float>((index * 131 + i) % 1000) * 0.01F;
    }
}
uint32_t label_of(uint64_t index) { return static_cast<uint32_t>(index % kClasses); }

void test_round_trip()
{
    section("ida y vuelta: ventanas etiquetadas se leen igual que se escriben");
    const std::string path = temp_path("rt");
    fs::remove(path);
    std::string error;
    auto ds = Dataset::create_or_append(path, kW, kF, kClasses, error);
    CHECK(ds != nullptr);
    if (!ds) {
        std::printf("  %s\n", error.c_str());
        return;
    }
    CHECK(ds->window_floats() == kW * kF);

    std::vector<float> w(kW * kF);
    constexpr uint64_t n = 200;
    for (uint64_t i = 0; i < n; ++i) {
        fill_window(i, w);
        CHECK(ds->append(label_of(i), w.data()));
    }
    CHECK(ds->count() == n);

    // Leer con un lector nuevo.
    auto rd = Dataset::open_read(path, error);
    CHECK(rd != nullptr);
    if (rd) {
        CHECK(rd->count() == n);
        CHECK(rd->window_samples() == kW && rd->feature_count() == kF && rd->classes() == kClasses);
        std::vector<float> got(kW * kF);
        std::vector<float> expected(kW * kF);
        bool ok = true;
        for (uint64_t i = 0; i < n; ++i) {
            uint32_t label = 999;
            if (!rd->read(i, label, got.data())) {
                ok = false;
                break;
            }
            if (label != label_of(i)) {
                ok = false;
            }
            fill_window(i, expected);
            for (uint32_t j = 0; j < kW * kF; ++j) {
                if (got[j] != expected[j]) {
                    ok = false;
                }
            }
        }
        CHECK(ok);
        uint32_t l = 0;
        std::vector<float> tmp(kW * kF);
        CHECK(!rd->read(n, l, tmp.data())); // fuera de rango
    }
    fs::remove(path);
}

void test_append_reopen()
{
    section("append: reabrir continúa desde donde iba");
    const std::string path = temp_path("append");
    fs::remove(path);
    std::string error;
    {
        auto ds = Dataset::create_or_append(path, kW, kF, kClasses, error);
        CHECK(ds != nullptr);
        std::vector<float> w(kW * kF, 0.5F);
        for (int i = 0; i < 50; ++i) {
            ds->append(3, w.data());
        }
        CHECK(ds && ds->count() == 50);
    }
    auto ds = Dataset::create_or_append(path, kW, kF, kClasses, error);
    CHECK(ds != nullptr);
    if (ds) {
        CHECK(ds->count() == 50); // la historia estaba
        std::vector<float> w(kW * kF, 0.25F);
        ds->append(5, w.data());
        CHECK(ds->count() == 51);
    }
    fs::remove(path);
}

void test_shape_mismatch()
{
    section("forma incompatible: se rechaza reabrir con otra forma");
    const std::string path = temp_path("shape");
    fs::remove(path);
    std::string error;
    {
        auto ds = Dataset::create_or_append(path, kW, kF, kClasses, error);
        CHECK(ds != nullptr);
    }
    // Distinto feature_count: debe fallar, no corromper.
    auto bad = Dataset::create_or_append(path, kW, kF + 1, kClasses, error);
    CHECK(bad == nullptr);
    fs::remove(path);
}

} // namespace

int main()
{
    test_round_trip();
    test_append_reopen();
    test_shape_mismatch();

    std::printf("\n%d comprobaciones, %d fallos\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
