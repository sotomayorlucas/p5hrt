# preprocess

Construcción del tensor de entrada a partir de la ventana: normalización,
clamp, cuantización, transposición e histogramas.

- `kernels.hpp` — versión escalar de referencia de cada operación. La
  cuantización replica la fórmula exacta de HailoRT (clip a limvals, luego
  `bankers_round(x/scale + zp)`), validada byte a byte contra la implementación
  de HailoRT: 16004 comparaciones, 0 discrepancias.
- `WindowQuantizer` — normaliza por feature y cuantiza una ventana a la entrada
  uint8 del modelo en una sola pasada. La versión fusionada se valida contra un
  camino de referencia por kernels separados; coinciden bit a bit. Ese es el
  hueco donde entraría la validación de NEON.

## Sobre NEON

Medido: el cuantizador escalar fusionado sobre una ventana de telemetría típica
(64 muestras × 16 features, 4 KB) cuesta **5.9 µs, un 0.20 % del periodo de
inferencia** — unas 500 veces por debajo del presupuesto de ~0.3 ms de MVP 0.

Por eso **no hay kernels NEON**: el roadmap los pide solo donde el profiler lo
justifique, y para ventanas de telemetría no lo justifica. El andamiaje de
validación fusionado-vs-referencia queda listo para cuando un workload de
ventana grande (a partir de ~256×64, donde el coste llega al 3 %) lo pida.
