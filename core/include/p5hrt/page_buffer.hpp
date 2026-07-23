#pragma once

#include <cstddef>
#include <cstdint>

namespace p5hrt {

// Buffer respaldado por mmap anonimo.
//
// HailoRT documenta que los buffers deben estar alineados a PAGE_SIZE para
// evitar copias intermedias, y que el tamano *reservado* de los buffers de
// salida tambien debe estarlo o se corrompe memoria al final de la ultima
// pagina. Reservar por mmap cumple las dos condiciones por construccion.
//
// El modo sin alinear existe unicamente para el experimento de MVP 0 que
// compara alineado contra no alineado: el mapeo sigue teniendo holgura de una
// pagina, solo se desplaza el puntero que se entrega a HailoRT.
class PageBuffer {
public:
    PageBuffer() = default;
    PageBuffer(size_t size, bool page_aligned);
    ~PageBuffer();

    PageBuffer(const PageBuffer &) = delete;
    PageBuffer &operator=(const PageBuffer &) = delete;
    PageBuffer(PageBuffer &&other) noexcept;
    PageBuffer &operator=(PageBuffer &&other) noexcept;

    uint8_t *data() const { return data_; }
    size_t size() const { return size_; }

    // Base y tamano del mapeo, que es lo que hay que pasar a dma_map.
    void *mapping() const { return mapping_; }
    size_t mapping_size() const { return mapping_size_; }

    // Toca todas las paginas para que el primer acceso del camino de medicion
    // no se lleve el fallo de pagina.
    void prefault();

    static size_t page_size();

private:
    void release() noexcept;

    void *mapping_ = nullptr;
    size_t mapping_size_ = 0;
    uint8_t *data_ = nullptr;
    size_t size_ = 0;
};

} // namespace p5hrt
