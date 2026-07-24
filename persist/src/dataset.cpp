#include "p5hrt/persist/dataset.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>

namespace p5hrt::persist {

namespace {

struct Header {
    uint64_t magic;
    uint32_t version;
    uint32_t window_samples;
    uint32_t feature_count;
    uint32_t classes;
    uint64_t count;
    uint8_t reserved[32];
};
static_assert(sizeof(Header) == 64, "la cabecera del dataset debe medir 64 bytes");

constexpr uint64_t kMagic = 0x50354453ULL; // "P5DS"
constexpr uint32_t kVersion = 1;

std::string errno_text(const char *what)
{
    return std::string(what) + " fallo: " + std::strerror(errno);
}

// Cada registro: etiqueta (uint32) + relleno (4) para alinear los floats a 8, y
// luego los floats de la ventana.
constexpr uint64_t kRecordHead = 8;

} // namespace

Dataset::~Dataset()
{
    if (fd_ >= 0) {
        ::close(fd_);
    }
}

uint64_t Dataset::record_offset(uint64_t index) const
{
    return sizeof(Header) + index * record_bytes_;
}

bool Dataset::write_count()
{
    // Solo se reescribe el campo count de la cabecera.
    const off_t off = offsetof(Header, count);
    return ::pwrite(fd_, &count_, sizeof(count_), off) == static_cast<ssize_t>(sizeof(count_));
}

std::unique_ptr<Dataset> Dataset::create_or_append(const std::string &path, uint32_t window_samples,
                                                   uint32_t feature_count, uint32_t classes,
                                                   std::string &error)
{
    if (window_samples == 0 || feature_count == 0 || classes == 0) {
        error = "forma de dataset inválida";
        return nullptr;
    }
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        error = errno_text("open");
        return nullptr;
    }

    const uint64_t record_bytes =
        kRecordHead + static_cast<uint64_t>(window_samples) * feature_count * sizeof(float);

    struct stat info {};
    if (::fstat(fd, &info) != 0) {
        error = errno_text("fstat");
        ::close(fd);
        return nullptr;
    }

    Header head{};
    if (info.st_size == 0) {
        head.magic = kMagic;
        head.version = kVersion;
        head.window_samples = window_samples;
        head.feature_count = feature_count;
        head.classes = classes;
        head.count = 0;
        if (::pwrite(fd, &head, sizeof(head), 0) != static_cast<ssize_t>(sizeof(head))) {
            error = errno_text("pwrite cabecera");
            ::close(fd);
            return nullptr;
        }
    } else {
        if (::pread(fd, &head, sizeof(head), 0) != static_cast<ssize_t>(sizeof(head)) ||
            head.magic != kMagic || head.version != kVersion) {
            error = "el fichero no es un dataset de P5HRT";
            ::close(fd);
            return nullptr;
        }
        if (head.window_samples != window_samples || head.feature_count != feature_count ||
            head.classes != classes) {
            error = "la forma del dataset existente no coincide";
            ::close(fd);
            return nullptr;
        }
    }

    auto ds = std::unique_ptr<Dataset>(new Dataset());
    ds->fd_ = fd;
    ds->window_samples_ = window_samples;
    ds->feature_count_ = feature_count;
    ds->classes_ = classes;
    ds->count_ = head.count;
    ds->record_bytes_ = record_bytes;
    ds->path_ = path;
    return ds;
}

std::unique_ptr<Dataset> Dataset::open_read(const std::string &path, std::string &error)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        error = errno_text("open");
        return nullptr;
    }
    Header head{};
    if (::pread(fd, &head, sizeof(head), 0) != static_cast<ssize_t>(sizeof(head)) ||
        head.magic != kMagic || head.version != kVersion || head.window_samples == 0 ||
        head.feature_count == 0) {
        error = "el fichero no es un dataset de P5HRT";
        ::close(fd);
        return nullptr;
    }
    auto ds = std::unique_ptr<Dataset>(new Dataset());
    ds->fd_ = fd;
    ds->read_only_ = true;
    ds->window_samples_ = head.window_samples;
    ds->feature_count_ = head.feature_count;
    ds->classes_ = head.classes;
    ds->count_ = head.count;
    ds->record_bytes_ =
        kRecordHead + static_cast<uint64_t>(head.window_samples) * head.feature_count * sizeof(float);
    ds->path_ = path;
    return ds;
}

bool Dataset::append(uint32_t label, const float *window)
{
    if (read_only_ || window == nullptr) {
        return false;
    }
    const uint64_t off = record_offset(count_);
    uint32_t head[2] = {label, 0}; // etiqueta + relleno
    if (::pwrite(fd_, head, sizeof(head), static_cast<off_t>(off)) !=
        static_cast<ssize_t>(sizeof(head))) {
        return false;
    }
    const uint64_t floats_bytes = record_bytes_ - kRecordHead;
    if (::pwrite(fd_, window, floats_bytes, static_cast<off_t>(off + kRecordHead)) !=
        static_cast<ssize_t>(floats_bytes)) {
        return false;
    }
    ++count_;
    return write_count(); // publica el nuevo recuento en la cabecera
}

bool Dataset::read(uint64_t index, uint32_t &label, float *window) const
{
    if (index >= count_ || window == nullptr) {
        return false;
    }
    const uint64_t off = record_offset(index);
    uint32_t head[2] = {0, 0};
    if (::pread(fd_, head, sizeof(head), static_cast<off_t>(off)) !=
        static_cast<ssize_t>(sizeof(head))) {
        return false;
    }
    label = head[0];
    const uint64_t floats_bytes = record_bytes_ - kRecordHead;
    if (::pread(fd_, window, floats_bytes, static_cast<off_t>(off + kRecordHead)) !=
        static_cast<ssize_t>(floats_bytes)) {
        return false;
    }
    return true;
}

} // namespace p5hrt::persist
