# stream

Plano de ingesta de MVP 2: fuentes de datos no visuales hacia tensores de
ventana.

- `SampleHistory` — historia circular de muestras de una fuente, un productor y
  un consumidor, sin cerrojo. El consumidor lee las últimas N muestras sin
  consumirlas (ventanas deslizantes) y valida con un índice monótono estilo
  seqlock que el productor no lapó la ventana durante la copia. Datos en
  atómicos relaxed: correcto según el modelo de memoria y sin coste en ARM64.
- `Windower` — construye ventanas de tamaño fijo hacia un tensor preasignado,
  sin bloquear ni asignar. Ventanas deslizantes o no superpuestas según el
  stride; bajo sobrecarga descarta las intermedias y clasifica la más fresca.

Cada fuente tiene su propia `SampleHistory`, sin mutex central compartido.

Pendiente en MVP 2: fuentes concretas (telemetría de la Pi), preprocesamiento
(en `preprocess/`) y el cableado al daemon.
