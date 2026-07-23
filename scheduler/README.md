# scheduler

Planificador multimodelo de MVP 3: dado un conjunto de solicitudes de varios
modelos y clientes, decide cuál corre a continuación en el único Hailo.

Lógica pura y determinista, sin hilos ni cerrojos, sin asignaciones tras la
construcción; el daemon lo llama bajo su cerrojo de control.

- **Prioridad con envejecimiento** — la prioridad manda en el caso normal, pero
  cada solicitud gana prioridad efectiva mientras espera, así que ninguna muere
  de hambre. Ventana de starvation acotada y predecible.
- **Cuota de trabajos en vuelo por cliente** — un cliente lento o agresivo no
  bloquea a los demás.
- **Desempate por plazo** más cercano, luego FIFO.
- **Agrupación suave por modelo activo** para no reconfigurar el Hailo sin
  necesidad, sin que la agrupación pese más que la prioridad.

Los perfiles latency/balanced/throughput (MVP 2) y el arbitraje multimodelo se
combinan aquí. El benchmark multimodelo y la integración con el daemon son el
resto de MVP 3.
