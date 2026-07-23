# MVP 0 — Laboratorio de rendimiento

Estado: `p5hrt-direct` terminado (pasos 3 a 5 del orden de implementación).
`p5hrt-bench` todavía no existe.

La línea base versionada está en `docs/baseline/` y se regenera con
`./scripts/baseline-direct.sh`. Todas las cifras de este documento salen de
ahí, sobre la plataforma congelada en `docs/platform/`.

## Qué mide `p5hrt-direct`

Carga un HEF por HailoRT sin ninguna capa propia en medio, reserva todos los
buffers antes de empezar, calienta, y mide una fase síncrona y una fase
asíncrona por cada profundidad de cola pedida. Registra latencias crudas
(p50/p90/p95/p99/máx), throughput sostenido, latencia de hardware del Hailo,
delta de heap, fallos de página, cambios de contexto y la térmica antes y
después.

Cada slot recibe exactamente la misma entrada determinista, así que las huellas
FNV-1a de las salidas deben coincidir entre slots y entre fases. Esa huella es
también lo que permitirá comprobar en MVP 1 que el daemon produce resultados
idénticos a la ejecución directa.

## Validación contra la referencia

`hailortcli run resnet_v1_50_h8l.hef` da 47.27 fps. `p5hrt-direct` da 47.7 fps
sobre el mismo modelo. El arnés no introduce sobrecarga apreciable y las cifras
son creíbles.

## Hallazgo principal: contexto único frente a multicontexto

De los ocho HEF `_h8l` que trae el sistema, **solo `yolov6n_h8l.hef` es de
contexto único**. Los otros siete son multicontexto, y la diferencia domina
todo lo demás.

**Multicontexto** (`resnet_v1_50_h8l`, 300 fotogramas):

| en vuelo | fps | p50 (ms) | hw (ms) |
|---|---|---|---|
| 1 | 47.6 | 20.96 | 15.36 |
| 2 | 47.7 | 41.93 | 15.36 |
| 4 | 47.7 | 83.89 | 15.36 |

El throughput no se mueve y la latencia se multiplica exactamente por la
profundidad. Añadir trabajos en vuelo no compra nada: solo hace cola.
`scrfd_2.5g_h8l` se comporta igual (166 → 176 fps entre profundidad 1 y 4, y
ahí se queda).

**Contexto único** (`yolov6n_h8l`, 1200 fotogramas):

| en vuelo | fps | p50 (ms) | p99 (ms) | hw (ms) |
|---|---|---|---|---|
| 1 (sync) | 114.8 | 8.65 | 11.32 | 6.98 |
| 1 | 116.1 | 8.41 | 10.51 | 6.98 |
| 2 | 233.3 | 8.30 | 11.71 | 6.99 |
| **3** | **343.3** | **8.43** | **11.45** | 7.02 |
| 4 | 352.8 | 11.24 | 13.10 | 7.08 |
| 5 | 354.6 | 14.05 | 15.15 | 7.12 |
| 6 | 355.1 | 16.86 | 18.88 | 7.15 |
| 8 | 354.8 | 22.49 | 24.38 | 7.17 |

## Profundidad de cola óptima

**Tres.** Es el criterio de salida que MVP 0 pedía identificar, y la respuesta
es más limpia de lo esperado:

- De 1 a 3 el throughput se multiplica por 2.96 **con la latencia p50 intacta**
  (8.41 → 8.43 ms). El hardware ya estaba segmentado internamente; hasta
  profundidad 3 solo se estaba desaprovechando.
- De 3 a 5 se ganan 11 fps más (+3.3 %) a cambio de +67 % de latencia p50.
- A partir de 5 el throughput es plano y todo lo que se añade es cola pura.

La latencia de hardware se mantiene en ~7.0 ms en todo el barrido y solo sube a
7.17 ms en profundidad 8. Es decir: el Hailo no se degrada por concurrencia. Lo
que crece a partir de profundidad 3 es tiempo de espera en el host, no tiempo
de inferencia.

Para el perfil `latency` de MVP 2, la profundidad es 3. Para el perfil
`throughput`, 5. La diferencia entre ambos es del 3 %, lo que sugiere que el
perfil `balanced` puede quedarse en 3 casi siempre.

## Dónde se va el tiempo

Con `yolov6n_h8l` a profundidad 1: periodo 8.41 ms, latencia de hardware
6.98 ms. Sobran 1.43 ms por fotograma (17 %) de host y transferencia. A
profundidad 3 el periodo baja a 2.91 ms mientras la residencia en hardware
sigue en 7.02 ms: el dispositivo mantiene tres fotogramas dentro a la vez.

Esto es lo que separa tiempo de host, tiempo de cola y tiempo de inferencia,
que era otro criterio de salida.

## Experimentos de buffers

Sobre `scrfd_2.5g_h8l`, fase síncrona de 400 fotogramas:

| configuración | fps | fallos de página menores | RSS |
|---|---|---|---|
| alineado, dma_map, pre-tocado | 165.5 | 0 | 0 |
| **sin alinear** | 166.9 | **8801** | **+164 kB** |
| sin dma_map | 167.4 | 0 | 0 |
| sin pre-tocar | 168.1 | 0 | 0 |

Ninguna de las tres variantes mueve el throughput: la diferencia entre ellas
(1.5 %) está dentro del ruido entre ejecuciones. Pero los buffers sin alinear
provocan 8801 fallos de página menores y 164 kB extra de RSS, que es la firma
de una copia interna de HailoRT.

Conclusión: **mientras la NPU sea el cuello de botella, la alineación no se
paga en throughput, se paga en trabajo de CPU y memoria.** En cuanto el host
tenga que hacer preprocesamiento de verdad (MVP 2), ese coste dejará de ser
invisible. Se mantienen los buffers alineados por mmap.

Que `--no-dma-map` no cueste nada medible sugiere que HailoRT cachea el mapeo
tras el primer uso. Habrá que revisarlo cuando los buffers vengan de un cliente
externo por memoria compartida, donde el mapeo no se puede amortizar igual.

## Afinidad de CPU

Fijar al núcleo 3 el hilo que lanza las inferencias, `yolov6n_h8l` a
profundidad 3, dos repeticiones de cada:

| | fps | p95 (ms) | p99 (ms) |
|---|---|---|---|
| sin fijar | 339.7 / 338.3 | 10.81 / 10.92 | 12.05 / 13.25 |
| núcleo 3 | 343.9 / 340.9 | 9.69 / 10.10 | 10.85 / 12.11 |

Alrededor de +1 % de throughput y −9 % en p95 y p99, consistente en ambas
repeticiones. Poco en la media, apreciable en la cola. Se activa en la línea
base.

Los hilos de callback de HailoRT no se fijan; solo el hilo que lanza. Fijar
también los de HailoRT queda para Beta 2, si el profiler lo justifica.

## Governor: `ondemand` frente a `performance`

Comparación pareada, misma configuración exacta en ambos casos
(`yolov6n_h8l`, profundidad 3, 1200 fotogramas, afinidad al núcleo 3), tres
ejecuciones de cada:

| governor | fps (media) | p50 (ms) | p95 (ms) | p99 (ms) | dispersión de fps |
|---|---|---|---|---|---|
| `ondemand` | 340.0 | 8.538 | 10.00 | 11.66 | 0.9 % |
| `performance` | 343.8 | 8.436 | 9.77 | 10.91 | 0.4 % |

`performance` gana en **todas** las métricas, siempre en la misma dirección:
+1.1 % de throughput, −1.2 % de p50, −2.3 % de p95 y **−6.4 % de p99**. Y
reduce a la mitad la dispersión entre ejecuciones.

La ganancia media es pequeña porque manda la NPU, pero **elimina una fuente de
varianza gratis**, que es exactamente lo que estorbaba para usar el p99 como
criterio de regresión.

Sobre un modelo multicontexto (`resnet_v1_50_h8l`, profundidad 1) no cambia
nada: 47.7 fps y 15.36 ms de latencia de hardware con los dos gobernadores. Lo
esperable cuando el dispositivo es el cuello de botella con holgura.

**Decisión:** la línea base de `docs/baseline/` sigue tomada con `ondemand`,
que es el estado congelado del sistema. `performance` queda recomendado para
las tandas de medición de `p5hrt-bench`, que deberá fijarlo y restaurarlo por
sí mismo en lugar de exigir que el sistema esté configurado de una manera
concreta. El sistema quedó restaurado a `ondemand` después del experimento.

## Reproducibilidad

Cinco ejecuciones consecutivas de `yolov6n_h8l` a profundidad 3, 800
fotogramas:

| ejecución | fps | p50 (ms) | p99 (ms) |
|---|---|---|---|
| 1 | 335.7 | 8.433 | 12.55 |
| 2 | 333.0 | 8.434 | 13.09 |
| 3 | 322.6 | 8.458 | 15.04 |
| 4 | 333.8 | 8.441 | 13.37 |
| 5 | 336.0 | 8.457 | 13.16 |

- **p50: 0.3 % de dispersión.** Es la métrica fiable.
- **throughput: 1.6 % de desviación típica**, con una ejecución claramente peor
  que el resto.
- **p99: 20 % de dispersión.** Con 800 muestras, el p99 son 8 valores: no hay
  suficiente señal. `p5hrt-bench` tendrá que medir más tiempo para que el p99
  sirva como criterio de regresión.

## Asignaciones y memoria

El delta de heap por fase se mantiene entre −2.9 kB y +2.5 kB en toda la línea
base, sobre fases de cientos o miles de fotogramas. Eso es menos de 0.01 bytes
por fotograma: **no hay asignación en el camino crítico**, ni por parte del
arnés ni por parte de HailoRT.

El delta de RSS máximo es cero en casi todas las fases. Los fallos de página
mayores son cero siempre.

## Lo que queda pendiente en MVP 0

| Criterio de salida | Estado |
|---|---|
| El benchmark es reproducible | Cumplido, con la reserva sobre p99 |
| Existe una línea base versionada | Cumplido (`docs/baseline/`) |
| Cinco ejecuciones con variación baja | Cumplido (p50 0.3 %, fps 1.6 %) |
| Se identifica la profundidad de cola óptima | Cumplido (3) |
| Punto donde el preprocesamiento limita al Hailo | **Pendiente** — necesita preprocesamiento simulado |
| Distinguir tiempo de host, cola e inferencia | Cumplido |
| Sin fugas de memoria en una prueba de una hora | **Pendiente** — `--duration 3600` |

Queda un experimento obligatorio: **PCIe Gen 2 frente a Gen 3**, que requiere
reiniciar con otro `config.txt`. Vale la pena hacerlo aunque el enlace no
parezca limitar: con 1.2 MB de entrada por fotograma a 355 fps son 436 MB/s,
que ya es una fracción apreciable de lo que da un carril Gen 3.

## Observaciones para más adelante

Los cambios de contexto son altos: `yolov6n_h8l` a profundidad 1 hace 31698
voluntarios y 22438 involuntarios en 1200 fotogramas, unos 45 por fotograma.
Bajan al subir la profundidad (28956 / 19968 en profundidad 8). No limita nada
hoy porque la NPU manda, pero es candidato a revisar en Beta 2.
