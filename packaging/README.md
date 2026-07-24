# packaging

## Beta 1: instalación funcional (esto)

Lo mínimo para que P5HRT y HomePulse corran como servicios del sistema en una
Raspberry Pi limpia y **sobrevivan a un reinicio**, sin contenedores. No es el
paquete Debian pulido -eso es el Release Candidate-.

- `systemd/p5hrtd.service` — el daemon de inferencia. Crea `/run/p5hrt` (socket)
  y `/var/lib/p5hrt` (modelos, registros) vía systemd, con endurecimiento y
  acceso al dispositivo Hailo.
- `systemd/homepulse.service` — la aplicación, arranca después del daemon y
  registra eventos en `/var/lib/p5hrt/homepulse.eventlog`.
- `install.sh` — crea el usuario/grupo del sistema `p5hrt`, instala binarios en
  `/usr/bin`, coloca modelos en `/var/lib/p5hrt/models` (actualizables sin
  reinstalar el daemon), instala las unidades y las habilita. Idempotente.
- `uninstall.sh` — lo deshace; `--purge` borra también datos y usuario.

Uso, tras compilar (`cmake --build build`) y tener los HEF de `models/telemetry`:

```sh
sudo ./packaging/install.sh
sudo reboot          # comprobar que arranca solo
systemctl status p5hrtd homepulse
homepulse --dump-log /var/lib/p5hrt/homepulse.eventlog
```

Los modelos van en `/var/lib` a propósito: actualizar el modelo es reemplazar el
HEF y el manifiesto y reiniciar el servicio, sin recompilar ni reinstalar el
daemon (criterio de salida de Beta 1).

El aislamiento de núcleo y la afinidad de CPU (obsesión con el hardware) van en
la unidad como comentario: se activan en Beta 2, con el core aislado por
`cmdline.txt`.

## Release Candidate: paquete Debian pulido (pendiente)

Paquete Debian ARM64, configuración en `/etc`, rotación de logs, guion de
diagnóstico y el resto del empaquetado de producción.
