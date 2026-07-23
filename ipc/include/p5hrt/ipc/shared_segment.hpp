#pragma once

#include <cstdint>
#include <string>

namespace p5hrt::ipc {

// Segmento de memoria compartida respaldado por memfd.
//
// memfd y no /dev/shm: no deja nada en el sistema de ficheros, el descriptor
// se pasa por el socket de control, y admite sellos.
//
// El daemon sella el tamano (F_SEAL_SHRINK | F_SEAL_GROW) antes de entregar el
// descriptor. Sin ese sello, un cliente podria truncar el segmento por debajo
// de lo que el daemon tiene mapeado y provocar SIGBUS en el daemon —o algo
// peor si hay DMA en curso sobre esas paginas.
class SharedSegment {
public:
    SharedSegment() = default;
    ~SharedSegment();

    SharedSegment(const SharedSegment &) = delete;
    SharedSegment &operator=(const SharedSegment &) = delete;
    SharedSegment(SharedSegment &&other) noexcept;
    SharedSegment &operator=(SharedSegment &&other) noexcept;

    // Lado daemon: crea, dimensiona, sella y mapea.
    static SharedSegment create(uint64_t bytes, const char *name, std::string &error);

    // Lado cliente: mapea un descriptor recibido. Comprueba que el tamano real
    // del descriptor es al menos `bytes` en lugar de fiarse de lo que diga el
    // mensaje de control.
    static SharedSegment attach(int fd, uint64_t bytes, std::string &error);

    bool valid() const { return data_ != nullptr; }
    int fd() const { return fd_; }
    void *data() const { return data_; }
    uint64_t size() const { return size_; }

private:
    void release() noexcept;

    int fd_ = -1;
    void *data_ = nullptr;
    uint64_t size_ = 0;
};

} // namespace p5hrt::ipc
