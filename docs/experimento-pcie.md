# Experimento PCIe Gen 2 frente a Gen 3

Último experimento obligatorio de MVP 0. Requiere reiniciar, así que se hace
una sola vez y con la mitad Gen 3 ya medida de antemano.

## Por qué importa aquí

El enlace es **x1**: el Pi 5 expone un solo carril, aunque el módulo Hailo-8L
anuncie x4 (`LnkCap` x4, `LnkSta` x1). Las cifras de un carril son:

| | bruto | útil tras TLP/DLLP |
|---|---|---|
| Gen 2 x1 | 5 GT/s × 8b/10b = 500 MB/s | ~400–450 MB/s |
| Gen 3 x1 | 8 GT/s × 128b/130b = 985 MB/s | ~800–900 MB/s |

El tráfico de `yolov6n_h8l` a 355 fps es:

- entrada 1 228 800 B × 355 = 436 MB/s
- salida 160 320 B × 355 = 57 MB/s
- **total ≈ 493 MB/s**

Gen 3 x1 va al ~58 % de su capacidad útil. **Gen 2 x1 no llega**: 493 MB/s está
por encima de los ~430 MB/s prácticos de un carril Gen 2.

## Predicción

Escrita antes de medir, para que el experimento pueda refutarla:

> Con Gen 2, el throughput debería quedar limitado alrededor de **300–320 fps**
> (430 MB/s ÷ 1.389 MB por fotograma ≈ 310), en lugar de los ~355 fps de
> Gen 3. La latencia de hardware no debería moverse: el Hailo tardaría lo
> mismo, simplemente recibiría los fotogramas más despacio.

Si Gen 2 diera ~355 fps, la estimación de overhead del enlace sería
optimista y habría que revisarla.

## Resultado

Medido. La predicción se cumple: `yolov6n_h8l`, afinidad al núcleo 3, ambas
mitades con la misma configuración (`docs/baseline/pcie-gen2.txt` y
`pcie-gen3.txt`).

| en vuelo | Gen 2 fps | Gen 3 fps | Gen 2 hw (ms) | Gen 3 hw (ms) |
|---|---|---|---|---|
| 1 | 114.7 | 112.1 | 7.16 | 6.98 |
| 2 | 221.4 | 224.7 | 7.30 | 6.99 |
| 3 | 302.5 | 336.9 | 7.39 | 7.01 |
| 4 | 303.6 | 351.9 | 7.43 | 7.09 |
| 5 | 303.5 | 354.6 | 7.46 | 7.13 |
| 8 | 303.7 | 354.7 | 7.49 | 7.19 |

**Gen 2 satura en 303.5 fps; Gen 3 en 354.7. La diferencia es del 14.4 %.** No
es ruido ni una formalidad: en este modelo, estar en Gen 3 vale un 14 % de
throughput.

La aritmética confirma que el bus es el límite en Gen 2:

- 303.5 fps × 1.389 MB por fotograma = **422 MB/s** de tráfico PCIe.
- Es exactamente el techo práctico de un carril Gen 2 x1 (~430 MB/s útiles).

El tensor de entrada de 1.2 MB es lo que domina: a 300+ fps son ~370 MB/s solo
de subida, y el enlace Gen 2 no da para más.

### Detalles que enseña la tabla

- **A profundidad 1 los dos enlaces empatan** (114.7 vs 112.1). Con un solo
  fotograma en vuelo el throughput es latencia pura, y la transferencia más
  lenta de Gen 2 se esconde dentro del ciclo serie. El límite del bus solo
  aparece cuando hay varios fotogramas compitiendo por él.
- **La latencia de hardware sube en Gen 2**, de 6.98 a 7.16 ms en el mejor caso.
  Esos ~180 µs son la transferencia más lenta del tensor de 1.2 MB, y crecen con
  la profundidad porque los fotogramas hacen cola en el enlace. La predicción de
  que "el hardware tarda lo mismo" era casi correcta: el cómputo tarda igual,
  pero la residencia medida incluye el transporte, y ése sí se alarga.
- **Gen 2 satura una profundidad antes** (rodilla en 3) porque el cuello del bus
  aparece antes que el del cómputo. Y su distribución es más estrecha en la
  rodilla (p50 9.88 ms, p99 10.75 ms): cuando el límite es el ancho de banda, el
  ritmo es muy regular.

### Consecuencia

Se restaura y se congela `dtparam=pciex1_gen=3`. La línea base de MVP 0 y el
daemon de MVP 1 están tomados en Gen 3, que es la configuración correcta y la
que queda fija. Este experimento justifica esa elección con un número: sin
Gen 3 se pierde un 14 % de techo en un modelo de entrada grande, y más aún en
modelos con tensores de entrada mayores.

## Procedimiento

La mitad Gen 3 ya está medida en `docs/baseline/pcie-gen3.txt`.

```sh
# 1. Ver el estado actual
./scripts/pcie-gen.sh status

# 2. Revisar el cambio sin aplicarlo
./scripts/pcie-gen.sh set 2

# 3. Aplicarlo (hace copia de seguridad de config.txt) y reiniciar
./scripts/pcie-gen.sh set 2 --yes
sudo reboot

# 4. Tras el reinicio, confirmar que el enlace bajo a 5.0 GT/s
./scripts/pcie-gen.sh status

# 5. Medir la mitad Gen 2 e imprimir la comparacion
./scripts/pcie-measure.sh gen2

# 6. Volver a Gen 3 y reiniciar
./scripts/pcie-gen.sh set 3 --yes
sudo reboot

# 7. Confirmar que se volvio a 8.0 GT/s
./scripts/pcie-gen.sh status
```

`pcie-gen.sh` no escribe nada sin `--yes`, guarda una copia con marca de
tiempo antes de tocar `config.txt`, y `restore` recupera la última copia.

`pcie-measure.sh` lanza exactamente la misma configuración en ambas mitades y
avisa si la etiqueta no concuerda con el enlace negociado, para que no se
archive una medición Gen 3 bajo el nombre `gen2`.

## Segunda variable del arranque: el tamaño de página

`config.txt` declara `kernel=kernel8.img` con el comentario *"required for QEMU
x86_64 emulation"*. Eso **no es el kernel por defecto del Pi 5**, que arranca
`kernel_2712.img`. La diferencia:

| kernel | release | páginas |
|---|---|---|
| `kernel_2712.img` (por defecto en Pi 5) | `...-rpt-rpi-2712` | 16 kB |
| `kernel8.img` (forzado aquí) | `...-rpt-rpi-v8` | 4 kB |

Toda la línea base está tomada con páginas de 4 kB. Consecuencias:

- El tensor de entrada de 1 228 800 bytes ocupa 300 páginas en lugar de 75.
  La cobertura del TLB sobre los tensores es cuatro veces menor.
- Los 2449 fallos de página menores del soak y el coste del preprocesamiento
  (1.9 GB/s para un recorrido lineal, que es poco para un A76) son candidatos
  a estar afectados por esto.
- `/proc/meminfo` no expone `Hugepagesize` en este kernel, así que la idea de
  estudiar huge pages en Beta 2 no es aplicable tal cual.

**No se ha tocado**, porque está puesto a propósito y cambiarlo probablemente
rompa la emulación QEMU. Pero queda registrado como parte de la plataforma
congelada y `p5hrt-probe` ahora lo avisa (`kernel.page_size`).

Si en algún momento interesa medir el efecto, el cambio es simétrico al de
PCIe: comentar `kernel=kernel8.img`, reiniciar, medir, restaurar. Merece la
pena solo si el preprocesamiento sigue siendo el cuello de botella después de
los kernels NEON de MVP 2.
