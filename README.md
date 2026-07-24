# P5HRT

Runtime de inferencia local para Raspberry Pi 5 con Hailo-8L.

P5HRT no es un servidor de IA genérico ni sustituye a HailoRT: usa HailoRT por
debajo y optimiza todo lo que ocurre alrededor de la NPU — adquisición,
preparación de tensores, memoria, planificación, IPC, postprocesamiento y
observabilidad.

El roadmap completo está en `docs/roadmap.md`. El orden de trabajo es estricto y
cada etapa tiene un criterio de salida medible.

## Estado

**MVP 2 funcional.** Motor de streaming no visual de punta a punta: telemetría
de `/proc` → ventanas → cuantización → clasificación en el Hailo, con `homepulse`
como aplicación de referencia. MVP 2 completo. MVP 3 completo: daemon multicliente y multimodelo (p5hrtd-mm).

- Plataforma congelada: `docs/platform/` — ver `docs/etapa-0.md`.
- Laboratorio de rendimiento: `docs/mvp-0.md`.
- Daemon de un modelo (MVP 1): `docs/mvp-1.md`. Verificación: `./scripts/mvp1-verify.sh`.
- Motor de streaming (MVP 2): `docs/mvp-2.md`. Aplicación: `apps/homepulse/`.

## Compilar

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
ninja -C build
```

Requiere HailoRT 4.23.0 exactamente (el `HailoRTConfig.cmake` que distribuye
Hailo solo acepta coincidencia exacta). Para compilar contra otra versión:
`-DP5HRT_HAILORT_VERSION=x.y.z`.

## p5hrt-probe

Informe reproducible del hardware, el firmware, el enlace PCIe, la térmica y los
modelos disponibles, con salida legible y salida JSON.

```sh
./build/tools/probe/p5hrt-probe            # texto
./build/tools/probe/p5hrt-probe --json     # JSON
./scripts/freeze-platform.sh               # regenera docs/platform/frozen.{txt,json}
```

El informe termina con las comprobaciones del criterio de salida de la Etapa 0.
El código de salida es 1 si alguna es de severidad error.

## p5hrt-direct

Ejecuta un HEF por HailoRT sin capas intermedias y mide latencias, throughput,
latencia de hardware, asignaciones y térmica. Es la referencia contra la que se
comparará el daemon.

```sh
./build/bench/direct/p5hrt-direct --hef /usr/share/hailo-models/yolov6n_h8l.hef \
    --frames 1200 --in-flight 1,2,3,4,5,6,8 --hw-latency --affinity 3
./scripts/baseline-direct.sh              # regenera docs/baseline/
```

Trae los experimentos obligatorios de MVP 0 como banderas: `--unaligned`,
`--no-dma-map`, `--no-prefault`, `--affinity`, `--scheduler`, `--duration`.

## p5hrt-bench

Recorre una matriz de profundidad de cola por coste de preprocesamiento y
repite cada celda, de modo que la variación entre ejecuciones es una columna
del informe en lugar de algo que haya que medir a mano.

```sh
./build/bench/suite/p5hrt-bench --hef /usr/share/hailo-models/yolov6n_h8l.hef \
    --in-flight 1,3,5 --preprocess 0,1,2,4,8 --repeat 3 --affinity 3
./scripts/baseline-bench.sh               # regenera el barrido versionado
```

## Estructura

| Área | Contenido |
|---|---|
| `core/` | Utilidades del runtime: lectura de `/proc` y `/sys`, escritura JSON, información del host |
| `hailo/` | Integración con HailoRT: identificación del dispositivo, inspección de HEF |
| `ipc/` | Memoria compartida y señalización entre daemon y clientes (MVP 1) |
| `scheduler/` | Planificación de trabajos (MVP 2 y 3) |
| `preprocess/` | Transformaciones escalares y NEON (MVP 2) |
| `bench/` | Microbenchmarks y pruebas sostenidas (MVP 0) |
| `tools/` | `p5hrt-probe` y, más adelante, `p5hrtctl` y `p5hrt-model` |
| `models/` | Manifiestos de modelos. Los HEF no se versionan |
| `apps/homepulse/` | Aplicación doméstica de referencia (Beta 1) |
| `packaging/` | Unidad systemd y paquete Debian (RC) |
| `docs/` | Roadmap, arquitectura, plataforma congelada y resultados |

## Principios

C++ en el camino crítico. Sin contenedores, sin HTTP en la inferencia, sin
asignaciones dinámicas después del calentamiento. Ninguna optimización se acepta
sin benchmark. Los detalles están en `docs/roadmap.md`.
