#pragma once

#include <string>

namespace p5hrt::ipc {

// Despertador entre procesos, sobre eventfd.
//
// El anillo lleva los datos; esto solo lleva la senal de "hay algo". Se usa
// junto con la bandera consumer_waiting del anillo, de modo que en marcha
// normal no se ejecuta ninguna llamada al sistema: solo se paga cuando el
// consumidor esta realmente dormido.
class Notifier {
public:
    Notifier() = default;
    ~Notifier();

    Notifier(const Notifier &) = delete;
    Notifier &operator=(const Notifier &) = delete;
    Notifier(Notifier &&other) noexcept;
    Notifier &operator=(Notifier &&other) noexcept;

    static Notifier create(std::string &error);
    // Toma posesion de un descriptor recibido por el socket de control.
    static Notifier adopt(int fd);

    bool valid() const { return fd_ >= 0; }
    int fd() const { return fd_; }

    void signal() const;
    void drain() const;

    // Espera a que haya senal. timeout_ms negativo espera indefinidamente.
    // Devuelve true si llego senal, false si vencio el plazo o hubo error.
    bool wait(int timeout_ms) const;

private:
    void release() noexcept;

    int fd_ = -1;
};

} // namespace p5hrt::ipc
