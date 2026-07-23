#include "p5hrt/ipc/shared_segment.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>

namespace p5hrt::ipc {

namespace {

std::string errno_text(const char *what)
{
    return std::string(what) + " fallo: " + std::strerror(errno);
}

} // namespace

SharedSegment::~SharedSegment()
{
    release();
}

void SharedSegment::release() noexcept
{
    if (data_ != nullptr) {
        ::munmap(data_, size_);
        data_ = nullptr;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    size_ = 0;
}

SharedSegment::SharedSegment(SharedSegment &&other) noexcept
    : fd_(std::exchange(other.fd_, -1)), data_(std::exchange(other.data_, nullptr)),
      size_(std::exchange(other.size_, 0))
{
}

SharedSegment &SharedSegment::operator=(SharedSegment &&other) noexcept
{
    if (this != &other) {
        release();
        fd_ = std::exchange(other.fd_, -1);
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}

SharedSegment SharedSegment::create(uint64_t bytes, const char *name, std::string &error)
{
    SharedSegment segment;
    if (bytes == 0) {
        error = "tamano de segmento cero";
        return segment;
    }

    const int fd = ::memfd_create(name, MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
        error = errno_text("memfd_create");
        return segment;
    }
    if (::ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
        error = errno_text("ftruncate");
        ::close(fd);
        return segment;
    }
    // A partir de aqui nadie puede cambiar el tamano, ni el cliente ni
    // nosotros. Se sella antes de mapear para que el mapeo ya sea inmutable en
    // extension.
    if (::fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) {
        error = errno_text("F_ADD_SEALS");
        ::close(fd);
        return segment;
    }

    void *data = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        error = errno_text("mmap");
        ::close(fd);
        return segment;
    }

    segment.fd_ = fd;
    segment.data_ = data;
    segment.size_ = bytes;
    return segment;
}

SharedSegment SharedSegment::attach(int fd, uint64_t bytes, std::string &error)
{
    SharedSegment segment;
    if (fd < 0 || bytes == 0) {
        error = "descriptor o tamano invalidos";
        return segment;
    }

    // El tamano real manda sobre el que anuncie el mensaje de control.
    struct stat info {};
    if (::fstat(fd, &info) != 0) {
        error = errno_text("fstat");
        return segment;
    }
    if (static_cast<uint64_t>(info.st_size) < bytes) {
        error = "el segmento recibido mide " + std::to_string(info.st_size) +
                " bytes, menos que los " + std::to_string(bytes) + " anunciados";
        return segment;
    }

    void *data = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        error = errno_text("mmap");
        return segment;
    }

    segment.fd_ = fd;
    segment.data_ = data;
    segment.size_ = bytes;
    return segment;
}

} // namespace p5hrt::ipc
