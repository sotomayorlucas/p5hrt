# engine

Despachador multimodelo de MVP 3: el corazón que compone planificador, backends,
trazado y métricas en un único bucle de despacho que arbitra sobre todos los
clientes y modelos.

La inferencia está detrás de la interfaz `Backend`: el daemon real la implementa
envolviendo un `HefSession` por modelo; las pruebas, con un mock que simula
latencia. Así toda la lógica de arbitraje se valida sin el dispositivo.

`Engine::step(now)` cosecha finalizaciones, actualiza trazas y métricas, y lanza
trabajo mientras el planificador tenga solicitudes elegibles y los modelos
tengan capacidad. Sin hilos ni cerrojos, sin asignaciones tras registrar los
backends: el daemon lo llama bajo su cerrojo.

La prueba de integración valida las tres piezas juntas: multicliente,
multimodelo, prioridad, anti-starvation, aislamiento de cliente lento, trazado
por muestra, métricas por cliente y modelo, y fallo de backend con cuota
liberada.

Falta el backend HailoRT real y su cableado en el daemon (multicliente), que
necesitan el dispositivo.
