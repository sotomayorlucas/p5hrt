# HomePulse

Aplicación de referencia. En MVP 2 es el orquestador que valida el flujo de
streaming no visual de punta a punta; la interfaz gráfica completa es Beta 1.

Ata las cuatro piezas del motor:

1. La fuente de telemetría (`stream::TelemetryReader`) captura de `/proc` en un
   hilo propio.
2. El motor de ventanas (`stream::Windower`) construye tensores de 64×16 sin
   asignar.
3. El cuantizador (`preprocess::WindowQuantizer`) los convierte a la entrada
   uint8 del modelo con los parámetros que el daemon publica.
4. El daemon (`p5hrtd` + `libp5hrt`) los clasifica en el Hailo.

Captura y proceso van en hilos distintos del despacho a la NPU, que es la
lección que MVP 0 dejó medida: preprocesar en el hilo de envío mata el
throughput.

## Uso

```sh
# El daemon con el modelo de telemetría (ver models/telemetry/).
p5hrtd --hef models/telemetry/telemetry.hef --socket /tmp/d.sock --affinity 3

# Tiempo real, 10 Hz. La primera ventana tarda 64/rate = 6.4 s en llenarse.
homepulse --socket /tmp/d.sock --interval-ms 100 --profile latency \
    --capture-cpu 1 --process-cpu 2

# Estrés: alimenta ventanas a máxima velocidad, para medir el techo del motor.
homepulse --socket /tmp/d.sock --stress --profile throughput
```

Perfiles: `latency` (una ventana por muestra, enviada al instante), `balanced`,
`throughput` (acumula, llena el pipeline).

## Estado del modelo

`models/telemetry/telemetry.hef` tiene la forma y el coste correctos pero pesos
sin entrenar: la clasificación todavía no es significativa. Entrenar es un paso
posterior que rellena los pesos sin cambiar la arquitectura ni el HEF. Lo que se
valida ahora es el flujo completo, las latencias por etapa y la estabilidad.
