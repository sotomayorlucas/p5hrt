# bench

Framework de benchmark: latencias p50/p90/p95/p99, throughput sostenido, desglose
por etapa, uso de CPU por núcleo, memoria residente, page faults, temperatura,
frecuencia, descartes y variación entre ejecuciones.

Pruebas de 30 s, 5 min y 60 min; carga constante y por ráfagas; profundidad de
cola variable; afinidad activada y desactivada; buffers fríos y calientes.

Ninguna optimización del proyecto se acepta sin una medición de aquí.

Se implementa en **MVP 0**.
