#include "p5hrt/ipc/notifier.hpp"

#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <utility>

namespace p5hrt::ipc {

Notifier::~Notifier()
{
    release();
}

void Notifier::release() noexcept
{
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

Notifier::Notifier(Notifier &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

Notifier &Notifier::operator=(Notifier &&other) noexcept
{
    if (this != &other) {
        release();
        fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
}

Notifier Notifier::create(std::string &error)
{
    Notifier notifier;
    const int fd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0) {
        error = std::string("eventfd fallo: ") + std::strerror(errno);
        return notifier;
    }
    notifier.fd_ = fd;
    return notifier;
}

Notifier Notifier::adopt(int fd)
{
    Notifier notifier;
    notifier.fd_ = fd;
    return notifier;
}

void Notifier::signal() const
{
    if (fd_ < 0) {
        return;
    }
    const uint64_t one = 1;
    // Un eventfd contador solo puede desbordar tras 2^64-1 senales sin drenar.
    // Si ocurriera, EAGAIN significa que el consumidor ya tiene mas trabajo
    // pendiente del que podra atender: perder esta senal no pierde el aviso.
    ssize_t written = 0;
    do {
        written = ::write(fd_, &one, sizeof(one));
    } while (written < 0 && errno == EINTR);
}

void Notifier::drain() const
{
    if (fd_ < 0) {
        return;
    }
    uint64_t value = 0;
    ssize_t read_bytes = 0;
    do {
        read_bytes = ::read(fd_, &value, sizeof(value));
    } while (read_bytes < 0 && errno == EINTR);
}

bool Notifier::wait(int timeout_ms) const
{
    if (fd_ < 0) {
        return false;
    }
    pollfd descriptor{};
    descriptor.fd = fd_;
    descriptor.events = POLLIN;

    int ready = 0;
    do {
        ready = ::poll(&descriptor, 1, timeout_ms);
    } while (ready < 0 && errno == EINTR);

    if (ready <= 0) {
        return false;
    }
    drain();
    return true;
}

} // namespace p5hrt::ipc
