#pragma once

#include <cstddef>
#include <cstdint>

namespace p5hrt::bench {

// Trabajo de CPU ejecutado sobre el tensor de entrada justo antes de cada
// envio.
//
// Existe para responder a un criterio de salida concreto de MVP 0: donde
// empieza el preprocesamiento a limitar al Hailo. No pretende parecerse a
// ninguna transformacion util; pretende costar una cantidad de CPU regulable
// con el mismo patron de acceso que tendra el preprocesamiento real, que es un
// recorrido lineal leyendo muestras crudas y escribiendo el tensor.
//
// Leer de un origen fijo en lugar de transformar en sitio no es un detalle:
// mantiene identico el tensor que se envia en cada fotograma, y por tanto sigue
// valiendo la comprobacion de que todos los slots producen la misma salida.
class Preprocessor {
public:
    virtual ~Preprocessor() = default;
    virtual void run(const uint8_t *source, uint8_t *destination, size_t size) = 0;
};

// Una pasada de origen a destino y `passes - 1` pasadas mas sobre el destino.
// Escalar a proposito: la version NEON llega en MVP 2 y esta sera su referencia
// de correccion y de coste.
class ScalarPreprocessor : public Preprocessor {
public:
    explicit ScalarPreprocessor(size_t passes) : passes_(passes) {}
    void run(const uint8_t *source, uint8_t *destination, size_t size) override;

private:
    size_t passes_;
};

} // namespace p5hrt::bench
