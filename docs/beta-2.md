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

_(benchmark posterior y decisión: abajo, tras el reinicio.)_
