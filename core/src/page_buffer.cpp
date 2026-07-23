#include "p5hrt/page_buffer.hpp"

#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>

namespace p5hrt {

namespace {

// Desplazamiento aplicado en modo no alineado. Un solo byte basta para romper
// cualquier alineacion que HailoRT pueda aprovechar.
constexpr size_t kMisalignment = 1;

size_t round_up(size_t value, size_t multiple)
{
    return ((value + multiple - 1) / multiple) * multiple;
}

} // namespace

size_t PageBuffer::page_size()
{
    static const size_t cached = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
    return cached;
}

PageBuffer::PageBuffer(size_t size, bool page_aligned)
{
    if (size == 0) {
        return;
    }
    const size_t page = page_size();
    // La holgura de una pagina cubre el desplazamiento del modo no alineado y
    // mantiene el tamano reservado multiplo de pagina en ambos modos.
    mapping_size_ = round_up(size + page, page);

    mapping_ = ::mmap(nullptr, mapping_size_, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping_ == MAP_FAILED) {
        const int saved = errno;
        mapping_ = nullptr;
        mapping_size_ = 0;
        throw std::runtime_error("mmap de " + std::to_string(size) + " bytes fallo: " +
                                 std::strerror(saved));
    }

    data_ = static_cast<uint8_t *>(mapping_) + (page_aligned ? 0 : kMisalignment);
    size_ = size;
}

PageBuffer::~PageBuffer()
{
    release();
}

void PageBuffer::release() noexcept
{
    if (mapping_ != nullptr) {
        ::munmap(mapping_, mapping_size_);
    }
    mapping_ = nullptr;
    mapping_size_ = 0;
    data_ = nullptr;
    size_ = 0;
}

PageBuffer::PageBuffer(PageBuffer &&other) noexcept
    : mapping_(other.mapping_), mapping_size_(other.mapping_size_), data_(other.data_),
      size_(other.size_)
{
    other.mapping_ = nullptr;
    other.mapping_size_ = 0;
    other.data_ = nullptr;
    other.size_ = 0;
}

PageBuffer &PageBuffer::operator=(PageBuffer &&other) noexcept
{
    if (this != &other) {
        release();
        mapping_ = std::exchange(other.mapping_, nullptr);
        mapping_size_ = std::exchange(other.mapping_size_, 0);
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}

void PageBuffer::prefault()
{
    if (mapping_ == nullptr) {
        return;
    }
    // Escribir, no leer: una pagina anonima leida se resuelve contra la pagina
    // cero compartida y el fallo de escritura llegaria igual mas tarde.
    volatile uint8_t *bytes = static_cast<volatile uint8_t *>(mapping_);
    for (size_t offset = 0; offset < mapping_size_; offset += page_size()) {
        bytes[offset] = 0;
    }
}

} // namespace p5hrt
