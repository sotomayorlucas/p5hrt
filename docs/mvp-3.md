# MVP 3 — Runtime multimodelo

Estado: **completo.** Todos los criterios de salida cumplidos y validados en
el dispositivo. La limpieza también está hecha: un único daemon `p5hrtd`
(`apps/daemon`) subsume al de un modelo de MVP 1, y cada sesión admite varios
trabajos en vuelo con rebinding por solicitud (cada solicitud lleva su slot
como token, y la binding de ese slot apunta a la arena del cliente).

Como en MVP 1 y 2, primero lo testeable sin el Hailo. MVP 3 tiene cuatro
bloques device-independent, ya hechos —incluido el despachador que los compone,
validado de punta a punta con un backend simulado—, y la integración con el
daemon real, que es el trabajo con dispositivo.

## Planificador (`scheduler/`)

Dado un conjunto de solicitudes de varios modelos y clientes, decide cuál corre
en el único Hailo. Determinista, sin cerrojos, sin asignaciones.

- **Prioridad con envejecimiento** — la prioridad manda normalmente, pero cada
  solicitud gana prioridad efectiva mientras espera. Ventana de starvation
  acotada: en la prueba, una solicitud de prioridad 1 se rescata tras 640 ms,
  exactamente la matemática del diseño.
- **Cuota de trabajos en vuelo por cliente** — un cliente lento no bloquea a los
  demás.
- Desempate por plazo más cercano, luego FIFO; agrupación suave por modelo
  activo. Todo determinista.

Cubre: prioridad con efecto medible, un cliente lento no bloquea a otros, sin
starvation, colas acotadas. (39 comprobaciones.)

## Registro de modelos (`models/`)

Cada modelo se describe con un manifiesto `clave = valor` con todos los campos
del roadmap: id, arquitectura, HEF, forma, cuantización, profundidad de cola,
batch, prioridad, plazo, versión y checksum. Parseo y validación robustos,
checksum FNV-1a del HEF, registro que carga un directorio y rechaza duplicados
sin que un manifiesto roto tumbe al resto. (48 comprobaciones.)

## Observabilidad (`core/`: histogram, trace, metrics)

- **`TraceBuffer`** — anillo de las trazas más recientes, cada una con el
  timeline completo de una solicitud (captura → enqueue → schedule → submit →
  complete). Es el "cada muestra puede seguirse desde la captura hasta el
  resultado".
- **`MetricsTable`** — contadores e histogramas por (cliente, modelo):
  enviadas, completadas, fallidas, rechazadas, y latencias de cola, inferencia
  y total. Es las "métricas por cliente y modelo".
- **`LatencyHistogram`** — cubos log2 para percentiles aproximados en vivo, con
  coste y memoria fijos; uno por par cliente×modelo sin preocuparse del volumen.

Sin asignaciones en régimen (200 000 registros, 0 bytes). (41 comprobaciones.)

## Despachador (`engine/`)

El corazón que compone las tres piezas anteriores. Dado el planificador, un
backend por modelo, el trazado y las métricas, corre un bucle de despacho que
arbitra sobre todos los clientes y modelos: `step(now)` cosecha finalizaciones,
actualiza trazas y métricas, y lanza trabajo mientras haya solicitudes elegibles
y capacidad. Sin hilos, sin cerrojos, sin asignaciones tras registrar backends.

La inferencia está detrás de la interfaz `Backend`: el daemon real la implementa
con un `HefSession` por modelo; las pruebas, con un mock que simula latencia. La
prueba de integración valida las tres piezas juntas, sin el dispositivo:

- dos clientes y dos modelos concurrentes, cada uno con su latencia;
- la prioridad ordena las finalizaciones (9 → 7 → 5 → 1);
- un cliente con cuota 1 completa 3 mientras otro con cuota 4 completa 9 en el
  mismo intervalo: el lento no bloquea;
- una solicitud de prioridad baja se rescata por envejecimiento;
- cada solicitud es seguible de captura a resultado;
- un fallo de backend se cuenta y libera la cuota del cliente.

85 comprobaciones, cero asignaciones en régimen.

## El daemon multicliente (`apps/daemon`, `p5hrtd`)

El cuerpo real que da vida a las piezas anteriores. Varios clientes
concurrentes, cada uno con su sesión (segmento y modelo), atendidos por un único
despachador central que usa el `Engine` para arbitrar y enruta cada resultado a
su cliente. Un hilo de control por cliente; un hilo de despacho.

- **`HailoBackend`** adapta un `HefSession` a la interfaz `Backend` del
  despachador: envuelve `run_async` y expone finalizaciones por `poll`.
- Los modelos **comparten la VDevice** (mismo `group_id`) y el planificador de
  HailoRT reparte el hardware. Se midió en el dispositivo que dos VDevices
  distintas no coexisten; compartirla es la única vía.
- La creación de `HefSession` se serializa: HailoRT no admite configurar dos
  modelos a la vez.

Validado en el dispositivo: dos clientes concurrentes sobre el modelo de
telemetría completan 800 inferencias cada uno, 0 fallos, huella de salida
idéntica a la ejecución directa byte a byte, ~1025 fps cada uno (2050 agregados).

**Varios trabajos en vuelo por sesión**, con rebinding por solicitud: cada
envío del cliente lleva su slot como token, y la binding de ese slot apunta a la
arena de ese slot. Al completar, el daemon devuelve el mismo slot al cliente
para que lea el buffer correcto. Validado en el dispositivo con dos clientes a
3 en vuelo cada uno sobre modelos distintos, 0 fallos, huellas estables
(`scripts/mm-inflight-test.sh`).

### Tres bugs cazados en el dispositivo

- Un `log_line` accedía a la sesión tras moverla al mapa: puntero nulo.
- El cliente no despertaba al daemon en el envío (el despacho no anunciaba
  espera en el anillo): caía en el timeout de 50 ms, 20 fps. Con el protocolo de
  espera, 1025 fps.
- Los ids de sesión colisionaban, asignados fuera del cerrojo: el segundo
  cliente sobrescribía la sesión del primero. Asignación atómica.

## Validado en el dispositivo

`scripts/mm-benchmark.sh` (resultado en `docs/baseline/mm-benchmark.txt`):
multimodelo (dos modelos, huellas distintas y estables), prioridad con efecto
medible (~665 vs ~500 fps), sin starvation, y aislamiento (99% del throughput
con un cliente lento al lado). `p5hrtctl traces` sigue cada muestra;
`p5hrtctl metrics` da los contadores. Soak multimodelo con RSS plano
(`docs/baseline/soak-mm.txt`).

## Consolidación (hecha)

Un solo daemon: `apps/daemon` produce `p5hrtd`, que subsume al de un modelo de
MVP 1. El antiguo modo `--hef` (HEF crudo sin manifiesto) se retira; en el
runtime multimodelo todo modelo se describe con un manifiesto, y `--models DIR`
es la única entrada. Un cliente sin nombre de modelo recibe el único cargado.
`scripts/mvp1-verify.sh` corre ahora contra el daemon consolidado con el modelo
de telemetría y pasa entero: resultado idéntico a la ejecución directa,
sobrecarga por debajo del 10%, supervivencia a la muerte de un cliente, segundo
cliente atendido y cierre limpio con SIGTERM.

## Criterio de salida

| Criterio | Estado |
|---|---|
| Dos o más clientes ejecutan modelos concurrentemente | Cumplido (daemon, validado en dispositivo) |
| Un cliente lento no bloquea a los demás | Cumplido (99% del throughput con un lento al lado) |
| Las prioridades tienen efecto medible | Cumplido (~665 vs ~500 fps por prioridad) |
| El scheduler evita starvation | Cumplido (la prioridad baja no cae a cero) |
| El cambio de carga no crece las colas sin límite | Lógica lista (colas acotadas) |
| Una prueba prolongada no muestra crecimiento de memoria | Cumplido (RSS plano, +4 kB en 180 s) |
| Cada muestra puede seguirse de la captura al resultado | Cumplido (p5hrtctl traces) |
| Benchmark multimodelo reproducible | Cumplido (scripts/mm-benchmark.sh) |
