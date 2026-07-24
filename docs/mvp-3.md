# MVP 3 — Runtime multimodelo

Estado: **piezas de lógica pura construidas y probadas; falta la integración con
el daemon**, que necesita el dispositivo.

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

## Lo que falta: integración con el daemon real

La lógica de arbitraje ya está y validada; falta darle un cuerpo real. Necesita
el dispositivo y es el cambio grande. El daemon de MVP 1 atiende a un cliente en
línea; MVP 3 requiere:

- Un `Backend` real: adaptador de `HefSession` a la interfaz del despachador,
  con `run_async` por debajo. Es lo único con dispositivo que le queda al
  despachador.
- Cargar un registro de modelos al arranque (varios HEF).
- Aceptar varios clientes concurrentes (bucle de aceptación con varias
  conexiones, no en línea), cada uno con su segmento de memoria compartida,
  todos alimentando el `Engine`.
- Exponer `TraceBuffer` y `MetricsTable` por `p5hrtctl`.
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
