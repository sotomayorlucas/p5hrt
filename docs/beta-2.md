# Beta 2 — Optimización profunda

Estado: **en curso.** Optimizar solo cuellos de botella demostrados. Cada
optimización lleva: hipótesis, benchmark anterior, cambio, benchmark posterior,
efecto en precisión, efecto en p99, y decisión de conservar o revertir.

La obsesión con el hardware, a la manera Naughty Dog: **medir primero**. No se
toca NEON, ni layout, ni PGO, sin que el perfil lo justifique.

## Instrumento de medición

`scripts/beta2-bench.sh`: latencia y jitter del camino real (cliente → daemon →
Hailo → cliente) a in-flight 1 -round-trip puro, donde el tail p99 importa-. Fija
el governor a `performance` mientras mide (quita el jitter de escalado de
frecuencia) y lo restaura al salir; pincha daemon y cliente en núcleos distintos;
varias repeticiones para ver la estabilidad.

## Perfil base (antes de optimizar)

`docs/baseline/beta2-baseline.txt`, governor performance, in-flight 1, sin
aislamiento:

```
e2e   p50 449  p90 492  p95 517  p99 638–835  max ~6000  (us)
daemon p50 438  p99 542–643
throughput ~2130 fps
```

Lectura del perfil:

- **El host es despreciable.** e2e p50 449 us, del que el daemon (encolado→fin,
  que incluye la NPU) es 438 us: el host añade ~11 us. Micro-optimizar el
  cuantizador con NEON o branchless sería tiempo perdido; no está en el camino
  caliente que duele.
- **El problema es el tail.** p99 sube a 638–835 us (1.4–1.9x el p50) y el **max
  se dispara a ~6000 us (13x el p50)**, variando entre tandas. Esa firma
  -latencia apretada con picos ocasionales de milisegundos- es jitter de
  planificador/timer.

Atribución (`/proc/interrupts`): el core 3 no recibe IRQs de dispositivo; sus
interrupciones son el **arch_timer** (5.1M, el tick del planificador) y los
**IPI1 de reprogramación** (17.9M). Ni el tick ni los IPI se pueden desviar en
caliente: solo los quitan parámetros de arranque. Por eso la primera optimización
es el aislamiento de núcleo, no el reparto de IRQs en runtime.

## Experimento 1 — Aislamiento de núcleo (core 3)

**Hipótesis.** Aislar el core 3 con `isolcpus=3 nohz_full=3 rcu_nocbs=3` y mover
las IRQs a los cores 0–2 (`irqaffinity=0,1,2`) quita el tick periódico y los IPI
de reprogramación del núcleo que corre el despacho del daemon, colapsando el tail
p99/max. El p50 (limitado por la NPU) no debería cambiar; la precisión tampoco
(no se toca el modelo).

**Cambio.** Añadir esos parámetros a `/boot/firmware/cmdline.txt` y reiniciar.
El daemon se fija al core 3 (`--affinity 3` + `taskset`).

**Realidad del hardware.** El kernel de la Pi **no** trae `CONFIG_NO_HZ_FULL`
(`dmesg`: "Housekeeping: nohz unsupported"), así que `nohz_full=3` se ignora: el
tick del timer sigue en el core 3. Lo que sí se aplica es `isolcpus=3` (core 3
fuera del balanceo del planificador → `isolated=[3]`, y los IPI1 de
reprogramación caen a ~0 en el core 3 en reposo) e `irqaffinity=0,1,2`.

**Benchmark posterior.** Con `isolcpus` activo, se instrumentó el `max` del
daemon (encolado→fin) para atribuir el tail:

```
                    e2e                    daemon (encolado->fin)
              p50  p90  p99   max      p50  p90  p99   max
sin aislar    449  492  638-835  ~6000   438   -   542-643   -
isolcpus=3    437  503  600-2265 5200-9648  428  480  530-608  695-940
```

**Efecto en p99:** ninguno robusto (dentro del ruido entre tandas). **Efecto en
precisión:** ninguno (no se toca el modelo). **Atribución decisiva:** el `max`
del daemon es ~700–940 us -apretado, estable, en el core aislado-, pero el `max`
e2e sigue en 5–10 ms. Todo el tail vive en `e2e − daemon` = el **camino de
vuelta** (el daemon termina → el cliente despierta y lee). El core del daemon
nunca fue la fuente del tail; el tail es la **latencia de despertar del cliente**,
en el core no aislado. La hipótesis queda **refutada por los datos**.

**Decisión: revertir.** El aislamiento del core del daemon no ataca el cuello de
botella demostrado y no da mejora medible; añade complejidad de arranque sin
justificación (roadmap: "toda optimización dudosa fue eliminada"). Se restaura el
`cmdline.txt` y se reinicia. Queda como nota: sin `CONFIG_NO_HZ_FULL`, la
Pi no ofrece aislamiento tickless; `isolcpus` solo no compra nada aquí.

## Experimento 2 — Spin adaptativo en la espera del cliente (ACEPTADO)

**Hipótesis.** El tail es la latencia de despertar del `eventfd`: el cliente hace
`complete_notifier_.wait()` (un syscall que bloquea) y paga la latencia de que el
planificador lo reprograme cuando el daemon señala. Como la finalización llega
~el tiempo de inferencia (~440 us) después del envío, si el cliente **sondea el
anillo en un bucle apretado durante esa ventana antes de bloquear**, caza el
resultado sin syscall y sin latencia de despertar. Fuera de la ventana cae al
bloqueo, así que en reposo no quema CPU.

**Cambio.** `Client::wait_completion` acepta `spin_us`: sondea con `try_receive`
+ `yield` (ARM) hasta `spin_us` antes de anunciar y bloquear. `bench_client`
gana `--spin-us`; `homepulse` usa 600 us (a 10 Hz, ~0.6% del periodo).

**Benchmark posterior.** Barrido con un solo daemon, 15000 tramas
(`scripts/beta2-spin-sweep.sh`):

```
spin_us   e2e_p50   e2e_p95   e2e_p99
   0        434       533       ~787
 300        434       514        699
 600        426       473        510
1200        424       471        507
```

**Efecto en p99:** **−35 % (787 → 510 us)**, robusto entre tandas, con meseta a
partir de 600 us (la ventana de inferencia + margen). **Efecto en p50:** −10 us
(la NPU manda). **Efecto en precisión:** ninguno (no se toca el modelo; la huella
de salida sigue estable). El `max` sigue ruidoso (evento raro, 1/5000, mezcla de
picos del propio daemon y tramas cuya inferencia supera la ventana de spin);
irrelevante para el duty cycle de 10 Hz.

**Decisión: conservar.** 600 us es el punto dulce. Es la única optimización que
ataca el cuello de botella demostrado y lo hace de forma medible.
