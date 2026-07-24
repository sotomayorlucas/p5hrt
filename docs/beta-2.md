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

**Matiz medido tras revertir.** Al quitar el aislamiento se ve que `isolcpus` SÍ
estabilizaba el `max` del propio daemon: con aislamiento, daemon max ~700–940 us;
sin él, daemon max **1.8–5.1 ms** (el hilo de despacho se preempta en un core
compartido). Es decir, el aislamiento no era inútil: reducía el tail del lado del
daemon. Pero ese tail (a) no era el cuello de botella demostrado -el tail e2e es
del lado del cliente, que arregla el spin-, y (b) es irrelevante para el duty
cycle de HomePulse (10 Hz, presupuesto 100 ms): un pico de 5 ms cada varios miles
de tramas no se nota.

**Decisión: revertir.** Para el producto (HomePulse 10 Hz) el aislamiento no se
justifica: no ataca el cuello demostrado, y su beneficio real (estabilizar el max
del daemon) no importa a 10 Hz. Además es solo parcial: sin `CONFIG_NO_HZ_FULL`
la Pi no da aislamiento tickless. Se restaura `cmdline.txt` y se reinicia. Queda
**documentado y disponible** por si un despliegue futuro con exigencia de latencia
o throughput lo necesita (ahí `isolcpus` + spin serían complementarios).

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

**Generaliza al régimen de throughput.** A in-flight 3 (pipeline lleno) el spin
también baja el p99 e2e ~30 % (3020 → 2200 us) con igual throughput; nunca
perjudica. **Decisión: conservar.** 600 us es el punto dulce. Es la optimización
que ataca el cuello de botella demostrado y lo hace de forma medible.

## Experimento 3 — LTO en builds de release (ACEPTADO como higiene)

**Hipótesis.** La optimización de todo el programa (inlining entre módulos)
recorta unos µs del camino de host.

**Cambio.** `CMAKE_INTERPROCEDURAL_OPTIMIZATION` en Release/RelWithDebInfo (off
con sanitizers y en Debug).

**Benchmark posterior** (in-flight 1, spin 600, 15000 tramas):

```
        e2e_p50  e2e_p95  e2e_p99   fps    binario
sin LTO   443      497      550    2190    4.94 MB
con LTO   440      492      535    2216    3.58 MB
```

**Efecto en p99/p50:** marginal (~3 us, ~1 % fps) -esperable: el host son ~11 us,
no es el cuello-. **Efecto en precisión:** ninguno (ctest 11/11 sigue verde; LTO
no destapó UB). **Beneficio real:** binario **28 % más pequeño**, sin riesgo ni
cambios de código. **Decisión: conservar** como higiene de release, no como
optimización de latencia.

## Caracterización del sistema (lo que el perfil enseñó)

- **La NPU es el techo de throughput:** ~2200 inf/s con este modelo, y se satura
  ya con 1 trabajo en vuelo (round-trip ~440 us ≈ 1/2270 fps). Subir el in-flight
  añade latencia, no throughput.
- **El host es despreciable** (~11 us): por eso NEON, PGO, precálculo de
  cuantización y huge pages se **descartan sin probar** -optimizarían un tramo que
  no está en el camino caliente-. El roadmap manda optimizar solo cuellos
  demostrados; el host no lo es.
- **El `max` residual es ruido de planificador no-RT:** picos de ms ocasionales
  que ni el spin ni `isolcpus` (parcial, sin `nohz_full`) eliminan del todo en un
  kernel no de tiempo real. Irrelevante para 10 Hz; se documenta, no se persigue.
