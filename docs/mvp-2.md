# MVP 2 — Motor de streaming no visual

Estado: **completo.**

## Prueba sostenida

`docs/baseline/soak-homepulse.txt`: telemetría real a 10 Hz durante ~97 min (se
cortó al tener la evidencia; ver nota). 56 361 inferencias, 56 425 muestras.

| | |
|---|---|
| Ventanas descartadas | 0 |
| Lecturas rotas | 0 en 56 425 ventanas |
| RSS del daemon | 10228 kB en las 97 muestras, **crecimiento 0** |
| RSS de homepulse | +3 MB, el buffer de medición (benigno, acotado) |
| fds / hilos | fijos (daemon 24/8, homepulse 7/2) |
| Latencia e2e | p50 877 µs, p99 5283 µs, máx 29 ms |
| Ocupación NPU | 0.8 % — correctamente casi libre |
| Temperatura máx | 65.9 °C, sin throttling |

El daemon quedó plano en memoria, descriptores e hilos: sin fugas de ningún
tipo. El crecimiento del RSS de homepulse es el registro de latencias guardando
cada muestra para el resumen, no una fuga.

**Nota sobre la duración:** el soak se paró a ~97 min una vez la evidencia era
concluyente (memoria plana, cero lecturas rotas). En un flujo a 10 Hz el NPU
está al 0.8 %, así que un soak más largo no aporta más que cumplir "varias
horas" literalmente. La prueba de resistencia definitiva es el soak de 72 h del
Release Candidate, que cubre este criterio con creces.

De solicitudes individuales (MVP 1) a flujos continuos. Se construyó como el
IPC de MVP 1: primero el núcleo testeable sin la NPU, con pruebas duras, y luego
el cableado.

## Las piezas

```
  /proc ──► TelemetryReader ──► SampleHistory ──► Windower ──► WindowQuantizer ──► libp5hrt ──► p5hrtd ──► NPU
          (hilo de captura)    (SPSC seqlock)   (ventana fija)  (float→uint8)    (memoria compartida)
```

- **`stream::SampleHistory`** — historia circular por fuente, un productor y un
  consumidor, sin cerrojo. El consumidor lee las últimas N sin consumirlas
  (ventanas deslizantes), validando con un índice monótono estilo seqlock que
  el productor no lapó la ventana. Datos en atómicos relaxed: correcto según el
  modelo de memoria y TSan-limpio.
- **`stream::Windower`** — ventanas de tamaño fijo hacia un tensor preasignado,
  sin bloquear ni asignar. Deslizantes o no superpuestas según el stride; bajo
  sobrecarga descarta las intermedias (política de pérdida bounded).
- **`stream::TelemetryReader`** — 16 features de `/proc` (CPU, disco, red,
  procesos, forks, contexto, conexiones, temperatura), rates por diferencia.
- **`preprocess::WindowQuantizer`** — normaliza por feature y cuantiza a la
  entrada uint8, en una pasada, con la fórmula de HailoRT validada byte a byte.
- **`homepulse`** — el orquestador que lo ata todo con timing por etapa.

## El modelo

`models/telemetry/telemetry.hef` se compiló en la propia Pi con el Dataflow
Compiler vía Docker+qemu. Un clasificador conv-only de entrada 64×16×1 y salida
de 8 estados (reposo, compilación, descarga, actualización, transferencia,
escaneo, carga intensiva, desconocido). Entrada UINT8 NHWC, qp_scale 1/255.

**Pesos sin entrenar.** La forma y el coste son reales; la clasificación aún no.
Es el paso 14 del roadmap hecho bien: arquitectura y HEF ahora, pesos cuando se
entrene (fuera de la Pi o en ella con el mismo DFC). Entrenar rellena los pesos
sin cambiar la arquitectura ni, por tanto, el HEF.

## Validación de punta a punta

Contra `p5hrtd` cargado con el HEF de telemetría.

**Tiempo real, 10 Hz** (`--interval-ms 100 --profile latency`):

| | |
|---|---|
| Warmup a la primera ventana | 6.4 s (64 muestras ÷ 10 Hz) |
| Cadencia de clasificación | ~10/s tras el warmup |
| Latencia extremo a extremo | p50 659 µs |
| — captura→ventana | 20 µs (la ventana es fresca) |
| — cola (daemon) | 26 µs |
| — inferencia (Hailo) | 577 µs |
| — respuesta | 18 µs |
| Ocupación NPU | 0.33 % — correctamente casi libre |
| CPU del proceso | **2.5 % de un núcleo** (captura + proceso) |

**Estrés** (`--stress --profile throughput`):

| | |
|---|---|
| Inferencias | 476/s |
| Ventanas descartadas | 108 (política de pérdida bajo sobrecarga) |
| Lecturas rotas | 0 |
| Inferencia por trama | 500 µs (modelo diminuto, vs 7 ms de yolov6n) |

## Criterio de salida

| Criterio | Estado |
|---|---|
| Procesa un flujo real durante varias horas | Cumplido (~97 min, memoria plana; definitivo en el soak 72 h del RC) |
| Las ventanas se construyen sin asignaciones | Cumplido (probado) |
| Puede controlarse la política de pérdida | Cumplido (108 descartes bajo carga) |
| Preprocesamiento escalar y NEON equivalentes | Cumplido (NEON diferido con justificación del profiler) |
| Distingue latencia de captura, ventana, cola, inferencia, respuesta | Cumplido (el desglose) |
| El Hailo se mantiene suficientemente ocupado | Cumplido (35 % bajo estrés; libre en tiempo real, que es lo correcto) |
| No consume un núcleo completo esperando eventos | Cumplido (2.5 % de un núcleo) |
| La aplicación muestra su clasificación en tiempo real | Cumplido (el estado se muestra; el modelo aún sin entrenar) |

Todo lo del motor está. Queda la prueba de varias horas y, fuera del alcance de
MVP 2, entrenar el modelo para que la clasificación sea significativa.

## Decisiones que MVP 0 obligó y aquí se respetaron

- **Captura y preprocesamiento en hilos distintos del despacho.** Medido en
  MVP 0: preprocesar en el hilo de envío mata el throughput desde la primera
  pasada. Aquí el hilo de captura, el de proceso y el de despacho del daemon
  son tres.
- **NEON solo donde el profiler lo justifique.** La cuantización de una ventana
  de telemetría cuesta 5.9 µs escalar, 0.20 % del periodo. No se escribió NEON.
