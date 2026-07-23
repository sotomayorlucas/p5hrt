# MVP 3 — Runtime multimodelo

Estado: **piezas de lógica pura construidas y probadas; falta la integración con
el daemon**, que necesita el dispositivo.

Como en MVP 1 y 2, primero lo testeable sin el Hailo. MVP 3 tiene tres bloques
device-independent, ya hechos, y la integración multicliente en el daemon, que
es el trabajo con dispositivo.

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

## Lo que falta: integración multicliente en el daemon

Necesita el dispositivo y es el cambio grande. El daemon de MVP 1 atiende a un
cliente en línea; MVP 3 requiere:

- Cargar un registro de modelos al arranque (varios HEF).
- Aceptar varios clientes concurrentes (bucle de aceptación con varias
  conexiones, no en línea).
- Un despachador central que arbitre con el `scheduler` sobre todos los
  clientes y modelos, enrutando cada finalización a su cliente.
- Cablear `TraceBuffer` y `MetricsTable` en el despacho, y exponerlos por
  `p5hrtctl`.
- Un benchmark multimodelo reproducible.

Mejor hacerlo con el Hailo libre y con calma, no compitiendo con un soak.

## Criterio de salida

| Criterio | Estado |
|---|---|
| Dos o más clientes ejecutan modelos concurrentemente | Pendiente (daemon) |
| Un cliente lento no bloquea a los demás | Lógica lista (cuota); falta integrar |
| Las prioridades tienen efecto medible | Lógica lista; falta integrar |
| El scheduler evita starvation | Lógica lista (envejecimiento); falta integrar |
| El cambio de carga no crece las colas sin límite | Lógica lista (colas acotadas); falta integrar |
| Una prueba prolongada no muestra crecimiento de memoria | Pendiente (soak multimodelo) |
| Cada muestra puede seguirse de la captura al resultado | Lógica lista (trace); falta integrar |
| Benchmark multimodelo reproducible | Pendiente |
