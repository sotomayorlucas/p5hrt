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

## Criterios de salida

Beta 1 termina cuando HomePulse se instala en una Pi limpia, arranca tras
reiniciar, registra y clasifica 24 h, no usa servicios externos, no guarda
contenido sensible innecesario, permite apagar cada fuente, muestra métricas del
runtime, permite marcar falsos positivos, y actualizar el modelo no exige
recompilar el daemon.
