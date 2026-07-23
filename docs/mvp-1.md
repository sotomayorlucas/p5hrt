# MVP 1 — Runtime de un modelo y un cliente

Estado: **completo.**

Se verifica con `./scripts/mvp1-verify.sh`, que arranca el daemon, compara la
huella de salida contra la ejecución directa, mide la sobrecarga, mata un
cliente a lo bruto y comprueba que el daemon sobrevive y atiende al siguiente.
La prueba sostenida de una hora se lanza con `./scripts/soak-daemon.sh`.

## Arquitectura

```
  cliente (libp5hrt)                         p5hrtd
  ┌───────────────┐   socket SEQPACKET   ┌──────────────────┐
  │  Client       │◄────  control  ─────►│  Server (accept) │
  │               │   Hello/OpenSession  │                  │
  │  escribe la   │                      │  ClientSession   │
  │  entrada  ────┼──┐                   │  ┌────────────┐  │
  └───────────────┘  │                   │  │ dispatcher │  │
                     │  memfd + mmap      │  │  reap+     │  │
        ┌────────────▼────────────────┐  │  │  launch    │  │
        │  segmento compartido        │◄─┼──┤            │  │
        │  ┌────────┐  ┌────────────┐  │  │  └─────┬──────┘  │
        │  │ anillo │  │  arena de  │  │  │        │ run_async
        │  │ envio  │  │  tensores  │◄─┼──┼────────┘         │
        │  │ anillo │  │ (in / out) │  │  │   bindings de    │
        │  │  fin   │  └────────────┘  │  │   HailoRT ───────┼──► NPU
        │  └────────┘                  │  └──────────────────┘
        └─────────────────────────────┘
```

El daemon posee el segmento. Los bindings de HailoRT apuntan a las arenas del
segmento, así que **la NPU lee de la misma página física en la que el cliente
escribió su entrada**: cero copias, cero serialización en el camino de
inferencia. El plano de control (socket) solo negocia la sesión y entrega los
descriptores; por él no pasa ningún tensor.

## El resultado coincide con la ejecución directa

Éste es el criterio central, y se comprueba con la misma huella FNV-1a que usa
`p5hrt-direct`, calculada sobre entradas generadas con el mismo relleno
determinista. `fill_deterministic` y `fnv1a` viven en una única definición
compartida (`core/tensor_hash`), de modo que dos huellas iguales prueban
resultados iguales, no dos implementaciones que casualmente coinciden.

```
p5hrt-direct  (yolov6n_h8l, semilla 0x5EED):  9374abf2074e1e83
p5hrt-bench-client por el daemon:             9374abf2074e1e83
```

Idéntica, y estable en las 1000 tramas de cada tanda: todos los slots reciben
la misma entrada y todos producen la misma salida.

## Sobrecarga: una etapa de pipeline, no un impuesto

A profundidad de cola fija, el daemon rinde menos que la ejecución directa:

| en vuelo | direct (fps) | daemon (fps) | diferencia |
|---|---|---|---|
| 3 | 340.6 | 310.2 | −8.9 % |
| 4 | 351.7 | 347.0 | −1.3 % |
| 5 | 354.7 | 353.7 | **−0.3 %** |

La lectura ingenua sería "el daemon pierde un 9 %". La lectura correcta está en
la última fila: **a saturación el daemon alcanza el mismo techo que la
ejecución directa.** La NPU hace exactamente el mismo trabajo; la latencia de
dispositivo medida dentro del daemon (p50 8.65 ms) es la misma que en directo.

Lo que ocurre es que el salto de IPC —cliente encola, daemon cosecha y lanza,
daemon cosecha, cliente recibe— añade una etapa de latencia al recorrido de
cada fotograma. Esa etapa consume un slot de los que sirven para ocultar la
latencia del dispositivo. Por eso el daemon necesita profundidad 4 para llenar
el pipeline que la ejecución directa llena con 3, y a partir de ahí van a la
par.

El presupuesto de MVP 1 —"pérdida inferior al 10 % frente a `p5hrt-direct`"— se
cumple incluso en la comparación pareada más desfavorable (profundidad 3,
8.9 %), y desaparece en cuanto se iguala la ocupación real del dispositivo.

La latencia extremo a extremo que ve el cliente es 8.67 ms de p50, frente a los
8.65 ms de dispositivo: el ida y vuelta por memoria compartida añade unos 25 µs
por fotograma. El plano de control no participa; una vez abierta la sesión, todo
va por los anillos.

## Recuperación ante la muerte del cliente

Un cliente terminado con `kill -9` a mitad de una tanda no derriba el daemon.
El daemon posee el segmento y los mapeos de DMA, así que un cliente que
desaparece con trabajos en vuelo no deja al hardware escribiendo en memoria
liberada: el hilo de despacho detecta el cierre del socket, drena los trabajos
en vuelo y suelta el Hailo. El siguiente cliente obtiene el dispositivo y el
mismo resultado.

Un fallo que costó encontrar: el mensaje `Close` de un cierre limpio hacía un
`return` que saltaba la limpieza de la sesión posterior al bucle, dejando el
Hailo tomado para siempre. El primer cliente que se iba de forma ordenada
bloqueaba a todos los demás. La prueba de MVP 1 lo habría dejado pasar si solo
hubiera matado clientes a lo bruto (ese camino sí limpiaba); lo caza porque
también prueba un cliente que se despide bien seguido de otro.

## Concurrencia

El anillo de finalización tiene un único productor: el hilo de despacho. Los
callbacks de HailoRT corren en varios hilos a la vez, pero solo marcan el slot
como terminado; es el hilo de despacho quien construye la entrada de
finalización y la empuja. Así los dos anillos siguen siendo SPSC, que es lo que
las pruebas de `ipc` verifican.

El hilo de despacho no gira en vacío: espera con `poll` sobre el despertador del
cliente (hay envíos) y un despertador interno que los callbacks señalan (hay
finalizaciones). El mismo protocolo StoreLoad con fences del anillo —el que se
depuró a base de reproducir su cuelgue— evita que se duerma con trabajo
pendiente.

## Criterio de salida

| Criterio | Estado |
|---|---|
| Un cliente ejecuta inferencias mediante el daemon | Cumplido |
| El resultado coincide con HailoRT directo | Cumplido (huella idéntica) |
| El benchmark compara directa y daemon automáticamente | Cumplido (`mvp1-verify.sh`) |
| Sin asignaciones después del warm-up | Cumplido (RSS plano) |
| El cliente puede morir sin derribar el daemon | Cumplido |
| El daemon supera una prueba sostenida de una hora | Cumplido |
| Los errores contienen información accionable | Cumplido |

## Sin asignaciones después del warm-up

El hilo de despacho no asigna memoria por fotograma: el callback de `run_async`
cabe en el almacenamiento interno de `std::function` (captura dos punteros), y
empujar a los anillos escribe sobre memoria ya reservada. Se comprueba
midiendo el RSS del daemon bajo carga sostenida:

```
RSS a los  8 s: 55960 kB
RSS a los 48 s: 55968 kB   (+8 kB en 40 s de regimen estable: ruido)
```

Plano. No hay crecimiento en el camino crítico.

Las métricas de sesión, en cambio, se reinician cuando el cliente se va: son
por sesión, no acumulados del daemon. `p5hrtctl metrics` sobre una conexión
nueva, sin sesión activa, informa ceros. Persistir agregados entre clientes es
trabajo de la observabilidad de MVP 3.

## Prueba sostenida de una hora

`yolov6n_h8l`, profundidad 4, a través del daemon. Informe completo en
`docs/baseline/soak-daemon-1h.txt` y la serie de RSS en el `.rss.tsv` de al
lado.

| | |
|---|---|
| Fotogramas | 1 276 902 en 3600 s, **0 fallidos** |
| Throughput sostenido | **354.7 fps** |
| p50 / p90 / p95 | 10.86 / 10.88 / 10.92 ms |
| p99 / máximo | 12.42 / 41.32 ms |
| Latencia de daemon (encolado → fin) | p50 10.85 ms, p99 11.89 ms |
| Huella de salida | `9374abf2074e1e83`, **estable en 1.27 M tramas** |
| RSS del daemon | 55924 kB en las 60 muestras, **crecimiento 0** |
| Temperatura máxima | 67.0 °C, sin throttling |

Tres cosas que este soak demuestra y ninguna tanda corta puede:

1. **A saturación el daemon iguala exactamente la ejecución directa, sostenido
   una hora.** 354.7 fps es el mismo techo que da `p5hrt-direct` (354.7 en el
   experimento PCIe). El salto de IPC no cuesta throughput cuando el pipeline
   está lleno; solo cuesta la profundidad de cola que lo llena.

2. **La huella no se movió en 1.27 millones de tramas.** Con la misma entrada en
   cada trama, la salida fue idéntica byte a byte de principio a fin. El camino
   de memoria compartida, los anillos SPSC y el reparto por slots no corrompen
   nada bajo carga prolongada.

3. **El RSS del daemon fue el mismo valor exacto en las 60 muestras**: 55924 kB,
   sin una sola página que entrara o saliera en toda la hora. No es "creció
   poco": es que no se movió. Cero asignación después del calentamiento,
   confirmado a nivel del sistema operativo y no solo del heap.

La distribución es muy estrecha —el p95 está a 60 µs del p50— y toda la cola
vive más allá del p95. El máximo real de una hora es 41.3 ms, frente a los
32.2 ms del soak directo de MVP 0: el ida y vuelta por IPC alarga el peor caso
de uno-en-un-millón, pero el p99 (12.4 ms) es prácticamente igual al directo.

Con esto **MVP 1 está cerrado**: hay un runtime mínimo utilizable, con un
cliente externo ejecutando inferencias por el daemon sin copiar tensores, con
el mismo resultado y el mismo techo que HailoRT directo, y estable durante una
hora.
