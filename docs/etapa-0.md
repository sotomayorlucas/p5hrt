# Etapa 0 — Preparación y congelamiento del objetivo

Registro de la plataforma sobre la que se construye P5HRT y de las decisiones
tomadas al congelarla. La foto reproducible completa está en
`docs/platform/frozen.txt` y `docs/platform/frozen.json`; se regenera con
`./scripts/freeze-platform.sh`.

## Hardware y sistema

| Elemento | Valor |
|---|---|
| Placa | Raspberry Pi 5 Model B Rev 1.1, 16 GiB |
| SoC | BCM2712, 4 × Cortex-A76 @ 1.5–2.4 GHz |
| Acelerador | Hailo-8L, M.2 B+M key, `HM21LB1C2LAE` |
| Serie | `HLDDLBB243301918` |
| Reloj NNC | 400 MHz |
| PCIe | `0001:01:00.0`, Gen 3 (8.0 GT/s), ancho x1 |
| Sistema | Debian 13 Trixie, kernel 6.12.62+rpt-rpi-v8 aarch64 |
| Tamaño de página | **4 kB** — `kernel8.img` forzado, no el `kernel_2712.img` de fábrica |
| HailoRT | 4.23.0 (biblioteca, driver y firmware, todos alineados) |
| Metapaquete | `hailo-all` 5.1.1 |
| Toolchain | g++ 14.2.0, CMake 3.31.6, Ninja 1.12.1 |
| Térmica en reposo | ~58–60 °C SoC, ~46 °C chip Hailo, `get_throttled` 0x0 |

### Notas de identificación

El firmware informa `Board Name: Hailo-8` pero `Device Architecture: HAILO8L`.
El nombre de placa no sirve para decidir compatibilidad de modelos; la
arquitectura sí. `p5hrt-probe` evalúa el criterio contra la arquitectura.

El enlace es x1 porque es lo que expone la ranura del Pi 5, no una
degradación: la velocidad negociada coincide con la máxima del dispositivo.
`config.txt` ya declara `dtparam=pciex1` y `dtparam=pciex1_gen=3`.

El Hailo-8L no implementa `query_health_stats`, así que la tensión on-die queda
sin informar en esta placa. La temperatura del chip sí está disponible por
`get_chip_temperature`.

## Decisiones

**HailoRT se toma de los paquetes oficiales de Raspberry Pi OS, no del código
fuente.** La versión instalada (4.23.0) soporta Hailo-8L y mantiene alineados
biblioteca, driver y firmware. Compilar la rama `hailo8` desde fuentes solo se
justificaría si necesitáramos un parche; hasta entonces añade una variable más
que congelar.

**La versión de HailoRT se fija de forma exacta en CMake.** El
`HailoRTConfigVersion.cmake` que distribuye Hailo exige coincidencia exacta, y
eso encaja con el proyecto: si la Pi cambia de HailoRT queremos enterarnos al
configurar, no a mitad de una tanda de benchmarks. Se puede mover con
`-DP5HRT_HAILORT_VERSION`.

**Se compila con `-mcpu=cortex-a76`.** La plataforma está congelada; no se
persigue portabilidad.

**Los avisos están activos y en cero.** `-Wall -Wextra -Wpedantic -Wconversion
-Wshadow` compilan limpio. `-Werror` existe tras `-DP5HRT_WERROR=ON` y debería
activarse en CI cuando exista.

**El governor se deja en `ondemand` por ahora.** MVP 0 tiene que comparar
`ondemand` contra `performance` de forma explícita; cambiarlo antes de medir
destruiría el punto de comparación.

### El kernel no es el de fábrica

`config.txt` declara `kernel=kernel8.img` para la emulación QEMU x86_64. El Pi
5 arranca por defecto `kernel_2712.img`, que usa páginas de 16 kB; el genérico
usa 4 kB. Toda la línea base está tomada con 4 kB, lo que cuadruplica el número
de páginas por tensor y reduce en la misma proporción la cobertura del TLB.

No se ha cambiado, porque está puesto a propósito. Pero es una diferencia real
respecto de una Pi de fábrica y **una línea base tomada aquí no es comparable
con una tomada en otra máquina** sin comprobar antes este ajuste. `p5hrt-probe`
lo avisa desde el hallazgo `kernel.page_size`. Detalles y procedimiento de
medición en `docs/experimento-pcie.md`.

## Avisos abiertos

`p5hrt-probe` informa cuatro avisos que hay que tener presentes al interpretar
cualquier medición. Ninguno es error, así que la plataforma queda congelada,
pero los cuatro afectan a mediciones futuras:

1. **`cpu.governor` — `ondemand`.** La frecuencia varía entre ejecuciones. MVP 0
   debe medir con ambos gobernadores y documentar la diferencia antes de elegir
   uno para la línea base.
2. **`memory.swap` — 2 GiB de swap activa.** Una sola página intercambiada
   arruina la latencia p99. Decidir en MVP 0 si se desactiva para las tandas de
   medición o para todo el sistema.
3. **`memory.memlock` — RLIMIT_MEMLOCK de 8192 kB.** Insuficiente para que el
   daemon de MVP 1 fije sus buffers. Habrá que subirlo por `limits.conf` o por
   la unidad systemd, o usar capabilities.
4. **`kernel.page_size` — páginas de 4 kB.** Ver la sección anterior.

## Criterio de salida

| Condición | Estado |
|---|---|
| El Hailo es identificado consistentemente | Cumplido |
| Un modelo oficial ejecuta correctamente | Cumplido — `p5hrt-direct` sobre tres HEF oficiales, validado contra `hailortcli run` |
| La Pi soporta una hora de carga sin throttling grave | **Pendiente** — `p5hrt-direct --duration 3600` |
| El informe completo se regenera con un solo comando | Cumplido (`./scripts/freeze-platform.sh`) |
| Las versiones del entorno están guardadas en el repositorio | Cumplido (`docs/platform/`) |

Queda una sola condición: la prueba sostenida de una hora. Los resultados de
las mediciones están en `docs/mvp-0.md`.

## Modelos disponibles

18 HEF oficiales en `/usr/share/hailo-models/`, listados con sus formas y
tamaños de trama en el informe congelado. Para MVP 0 hacen falta tres tamaños:

- **Pequeño**, para medir la sobrecarga del host.
- **Mediano**, para el equilibrio CPU-NPU.
- **Pesado**, para acercarse a la saturación del Hailo.

Los HEF con sufijo `_h8l` están compilados para esta arquitectura. Los `_h8` y
`_h10` están presentes pero apuntan a Hailo-8 y a generaciones posteriores; no
sirven como referencia en esta placa.
