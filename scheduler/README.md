# scheduler

Planificación de trabajos: perfiles `latency`, `balanced` y `throughput`,
políticas de overflow y, más adelante, arbitraje entre varios modelos y clientes
con prioridad, deadline y protección contra starvation.

El primer algoritmo será sencillo y determinista. Nada "inteligente" antes de
tener evidencia de que hace falta.

Se implementa en **MVP 2** (perfiles) y **MVP 3** (multimodelo).
