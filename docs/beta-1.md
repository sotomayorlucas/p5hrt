# Beta 1 — HomePulse

Estado: **en curso.** La primera aplicación doméstica completa sobre P5HRT.
HomePulse observa el sistema de forma totalmente local, clasifica estados
generales y detecta desviaciones, sin bloquear nada y sin salir a ningún
servicio externo.

Como en los MVP, primero lo testeable sin el Hailo y con métricas desde el
primer prototipo. El trabajo se parte en incrementos, cada uno entregable.

## Incrementos

1. **Fuentes conmutables + contrato de features** (device-independent).
2. **Persistencia y registro de eventos** (acotado, sin contenido sensible).
3. **Modelo real**: captura etiquetada en la Pi, entrenamiento fuera, cuantización,
   validación de pérdida, compilación a HEF, manifiesto firmado, comparación
   offline/dispositivo.
4. **Interfaz local** fuera del camino crítico: estado, línea temporal, carga de
   CPU y Hailo, latencias, salud, y marcado de falsos positivos.
5. **Instalación con systemd**: Pi limpia, arranque tras reinicio, `/run/p5hrt`,
   usuario y grupo del sistema.

## 1. Fuentes de telemetría conmutables

La telemetría se descompone en **fuentes** independientes, cada una un grupo de
`/proc` o `/sys` que se puede apagar por separado (criterio de salida de Beta 1:
"permite apagar individualmente cada fuente").

Fuentes (`stream::TelemetrySource`): `cpu`, `memory`, `disk`, `network`,
`process`, `connections`, `thermal`. Un `SourceSet` marca las activas; el
`TelemetryReader` solo lee `/proc` de esas. Apagar una fuente **deja sus features
a cero**: el vector conserva su tamaño fijo (contrato del modelo), solo se anula
su aporte. `source_of_feature()` mapea cada feature a su fuente; los tests
comprueban que apagar una fuente anula exactamente sus features y ninguna otra.

`homepulse --disable-source NOMBRE` (repetible) apaga fuentes desde la línea de
órdenes; al arrancar imprime el estado de cada una. Un nombre desconocido es un
error, no un apagado silencioso.

Validado: `p5hrt-telemetry-tests` (207 comprobaciones) cubre el mapa
feature↔fuente, nombres únicos, y el aislamiento del apagado sobre `/proc` real.
End-to-end con dos fuentes apagadas y el flujo de inferencia intacto (2685
inferencias en 5 s de estrés, 50 % de ocupación del Hailo, 0 lecturas rotas).

### Pendiente en este bloque (incremento 1b)

Añadir las señales que Beta 1 pide y que aún no existen —tasa de creación de
conexiones, throttling (`vcgencmd`/`/sys`), vecinos de red conocidos
(`/proc/net/arp`), y consultas DNS (opcional, degrada a cero si no hay datos)—.
Cambian el ancho del vector de features, así que van con la recompilación del
HEF; se hace una vez, junto al entrenamiento del modelo real (incremento 3), para
no capturar dos veces.

## 2. Registro de eventos persistente

Módulo `persist`: un anillo circular de tamaño fijo respaldado por un fichero en
disco (`persist::EventLog`, mmap `MAP_SHARED`). Se reserva entero al abrir; en
régimen, `append` no asigna ni crece el fichero, y al llenarse sobrescribe el
evento más antiguo -nunca crece sin límite-. **Sobrevive a reinicios**: si el
fichero existe y es compatible, se reusa con su historia intacta (criterios de
Beta 1: registrar 24 h, arrancar tras reiniciar).

Cada `EventRecord` mide 64 bytes (una línea de caché) y guarda solo señales
**agregadas y no sensibles**: estado clasificado, estado anterior, confianza
(separación top-1 en [0,1]), banderas (transición / latido / baja confianza) y
una instantánea numérica cuantizada de la telemetría. Nunca nombres de proceso,
direcciones ni consultas: no hay contenido sensible que filtrar (criterio de
Beta 1: no almacenar contenido sensible innecesario).

Un único escritor (HomePulse); los lectores pueden ser otros procesos (la
interfaz de la Beta 1) que mapean el fichero de solo lectura. La consistencia se
valida al estilo `SampleHistory`: contra el índice global de escritura, no con un
seqlock por ranura -que tiene una ventana de lectura rota-. Se comprueba que el
escritor no lapó el rango copiado; si lo hizo, se rechaza el lote entero.

HomePulse emite un evento **al cambiar de estado o en un latido por segundo** (no
en cada inferencia: a 10 Hz serían 864k/día inútiles) con `--log-path`. Con el
modelo sin entrenar la confianza es ~0.06 y todos los eventos salen marcados de
baja confianza -exactamente el estado "modelo sin confianza suficiente"; el
modelo real (incremento 3) dará confianza de verdad-. `--dump-log RUTA` vuelca un
registro a texto: es el contrato de datos que consumirá la interfaz.

Validado: `p5hrt-event-log-tests` (32 comprobaciones) cubre ida y vuelta,
sobrescritura circular, límite de lectura, supervivencia a reabrir el fichero,
reinicio ante capacidad incompatible, y el seqlock bajo escritor y lector
concurrentes (0 lecturas rotas en >1000 lecturas), **limpio bajo
ThreadSanitizer**. End-to-end: HomePulse registra, un segundo arranque reusa el
fichero con su historia, y el volcado muestra la línea temporal.

## 4. Marcado de falsos positivos (base de la interfaz)

Primer trozo de la interfaz: el mecanismo para marcar falsos positivos (criterio
de Beta 1). Un evento mal clasificado se corrige con
`homepulse --mark REGISTRO --event SEQ --correct ESTADO`, que anexa a un registro
de correcciones -otro `EventLog`, en `REGISTRO.corr`- un apunte con el estado
correcto que da el humano y el que predijo el modelo (`kFlagCorrection`). El
volcado (`--dump-log`) carga las correcciones y anota cada evento corregido con
su nueva etiqueta. Las correcciones son el material de reetiquetado para el
reentrenamiento del modelo (incremento 3).

Un nombre de estado inexistente es un error con la lista de estados válidos, no
un marcado silencioso. Validado end-to-end (`scripts/homepulse-mark-check.sh`):
marcar un evento, rechazar un estado inválido, y ver la anotación en el volcado.

**Vista viva** (`homepulse --view REGISTRO`): la interfaz de solo lectura, fuera
del camino crítico -consume eventos ya procesados, no participa de la
inferencia-. Compone la línea temporal del registro (estado actual, últimos
eventos, correcciones anotadas, contadores de transiciones y baja confianza) con
las **métricas del runtime del daemon** (clientes, sesiones, en vuelo,
throughput, ocupación del Hailo, uptime), refrescando cada segundo. Al pie
recuerda cómo marcar un falso positivo.

Construir la vista destapó un fallo real: el daemon nunca rellenaba `uptime_ns`
ni `busy_ns` en la respuesta de métricas, así que el throughput y la ocupación de
la NPU salían en blanco tanto en `p5hrtctl metrics` como en la vista. Corregido:
el servidor marca su arranque y suma las inferencias (media x cuenta) para el
tiempo de NPU ocupada. Ahora `p5hrtctl metrics` da uptime, throughput y ocupación
reales (p.ej. 533 fps, 55.8 %).

Queda como remate (más adelante en Beta 1) el marcado interactivo desde la propia
vista y las latencias por etapa; el contrato de datos -eventos + correcciones-
y la composición con las métricas ya están.

## 3. Modelo real: captura de datos (groundwork)

El modelo es hoy de pesos aleatorios; para que la clasificación signifique algo
hay que entrenarlo con datos reales. Primer paso, neutral y ya hecho: la
**captura de datos de entrenamiento**.

Módulo `persist::Dataset`: un fichero append-only de ventanas etiquetadas -a
diferencia del registro de eventos, aquí nada se sobrescribe-. Guarda la ventana
en crudo (float, antes de cuantizar) para que el entrenador normalice como
quiera; cabecera con la forma (ventana, features, clases) que se valida al
reabrir, para no mezclar formas.

`homepulse --record DATASET --label ESTADO --duration N` graba ventanas
etiquetadas sin daemon ni inferencia: el operador lanza la actividad (compilar,
descargar, reposo…) y graba unos minutos con esa etiqueta; se acumulan varias
sesiones en el mismo fichero. `homepulse --dataset-info DATASET` muestra la forma
y el reparto por etiqueta, para ver si las clases quedan equilibradas antes de
entrenar.

Validado: `p5hrt-dataset-tests` (215 comprobaciones) -ida y vuelta, continuación
al reabrir, rechazo de forma incompatible-. End-to-end
(`scripts/homepulse-record-check.sh`): grabar dos etiquetas al mismo dataset
(4687 ventanas) y contarlas con `dataset-info`.

### Canalización de entrenamiento (hecha, bootstrap sintético)

La canalización completa vive en `models/telemetry/`, en una capa offline (un
venv con torch/onnx, separado del build de C++). Estrategia elegida: **(b)
sintético primero** para probar el flujo de punta a punta, **(a) captura real
después** para la precisión.

- `config.py` comparte el contrato con `telemetry_model.hpp` (FEATURE_SCALE,
  STATE_NAMES): el modelo se entrena sobre la MISMA representación que ve en
  inferencia (features en crudo x escala, recortadas a [0,1]).
- `dataset_io.py` lee/escribe `.p5ds` idéntico a `persist::Dataset` -validado bit
  a bit: lo que escribe Python lo lee `homepulse --dataset-info` y al revés-.
- `gen_synthetic.py` genera un dataset sintético etiquetado por heurística
  (perfiles de feature por estado en unidades crudas).
- `train.py` normaliza con FEATURE_SCALE, entrena una convnet con la MISMA
  arquitectura del HEF (solo cambian los pesos) y exporta ONNX + calibración.
- `compile_hef.py` cuantiza y compila a HEF con el DFC, calibrando con datos del
  modelo. `sign_manifest.py` escribe el FNV-1a del HEF en el manifiesto.
- `pipeline.sh` orquesta dataset→entrenar→compilar→firmar.

Validado de punta a punta en el dispositivo: entrenamiento `val_acc 1.000` sobre
el sintético; ONNX comprobado con onnxruntime (1.000); compilado a HEF con el
DFC; **el daemon carga el manifiesto firmado sin error de checksum** (la firma
FNV-1a de Python casa con la de C++); y la clasificación **responde**: en reposo
dice `reposo`, bajo carga cambia de estado. `scripts/model-deploy-check.sh`.

### Lo que falta para precisión de producción (paso a, herramienta lista)

El modelo sintético prueba la canalización, pero **no generaliza a la telemetría
real**: la firma real de una carga de CPU no coincide con el perfil sintético de
"compilacion", así que bajo carga clasifica mal y con baja confianza -honesto: el
propio modelo lo marca-. La precisión de verdad sale de **capturar sesiones
reales** con `homepulse --record` (compilar, descargar, reposo…), reentrenar con
el mismo `pipeline.sh --skip-gen`, y desplegar. La máquina ya está; es trabajo de
recopilación, no de código.

## 5. Instalación con systemd

Instalación funcional en una Pi limpia que sobrevive a un reinicio, sin
contenedores (criterios de salida: se instala en una Pi limpia; arranca tras
reiniciar). No es el paquete Debian pulido -eso es el Release Candidate-.

En `packaging/`: dos unidades systemd (`p5hrtd.service`, `homepulse.service`) y
`install.sh`/`uninstall.sh`. systemd crea `/run/p5hrt` (socket) y
`/var/lib/p5hrt` (modelos y registro de eventos) con el dueño correcto; el daemon
ya no depende de que exista el directorio. Las unidades corren como el usuario de
sistema `p5hrt`, con endurecimiento (`ProtectSystem=strict`, `NoNewPrivileges`,
`PrivateTmp`…) y acceso solo al `/dev/hailo0`. El acceso al Hailo va por la regla
udev que lo deja en 0666, sin grupo especial.

Los modelos se instalan en `/var/lib/p5hrt/models`: actualizar el modelo es
reemplazar el HEF y el manifiesto y reiniciar el servicio, sin recompilar ni
reinstalar el daemon (criterio: actualizar el modelo no exige recompilar el
daemon). La afinidad de CPU y el aislamiento de núcleo quedan comentados en la
unidad, para Beta 2.

Validado hasta donde se puede sin tocar el sistema: `systemd-analyze verify`
acepta ambas unidades (solo avisa de que los binarios aún no están en `/usr/bin`,
lo que la instalación resuelve) y `bash -n` los guiones. Las líneas de `ExecStart`
usan las mismas opciones ya validadas en el dispositivo. La prueba real
-`sudo ./packaging/install.sh` y reiniciar- modifica el sistema y la hace el
operador.

## Criterios de salida

Beta 1 termina cuando HomePulse se instala en una Pi limpia, arranca tras
reiniciar, registra y clasifica 24 h, no usa servicios externos, no guarda
contenido sensible innecesario, permite apagar cada fuente, muestra métricas del
runtime, permite marcar falsos positivos, y actualizar el modelo no exige
recompilar el daemon.
