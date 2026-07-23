# Roadmap de P5HRT

## Runtime de inferencia ultrarrápido para Raspberry Pi 5 + Hailo

## 1. Visión del producto

P5HRT será un runtime de inferencia local diseñado específicamente para:

* Raspberry Pi 5.
* Arquitectura ARM64 y Cortex-A76.
* Hailo-8L como objetivo principal.
* Hailo-8 como objetivo secundario.
* Raspberry Pi OS de 64 bits.
* Modelos cuantizados y compilados en formato HEF.
* Flujos continuos de datos no visuales: red, audio, telemetría, archivos y sensores.

No será un servidor de IA genérico. No intentará reemplazar ONNX Runtime, TensorFlow Lite ni HailoRT. Será una capa especializada que use HailoRT por debajo y optimice todo lo que ocurre alrededor de la NPU: adquisición, preparación de tensores, memoria, planificación, comunicación entre procesos, postprocesamiento y observabilidad.

El producto final tendrá dos dimensiones:

1. Un runtime reutilizable para aplicaciones de inferencia.
2. Una aplicación doméstica de referencia que demuestre su rendimiento real.

La aplicación de referencia será provisionalmente **HomePulse**, un monitor local que reconoce patrones de actividad de la Raspberry y de la red doméstica sin utilizar cámaras.

---

## 2. Principios no negociables

El camino crítico deberá cumplir estas reglas:

* C++ en adquisición, preprocesamiento, inferencia e IPC.
* Python solamente para entrenamiento, experimentación y herramientas offline.
* Ningún contenedor en la instalación de producción.
* Ninguna API HTTP en el camino de inferencia.
* Memoria reservada durante el arranque.
* Cero asignaciones dinámicas después del calentamiento.
* Tensores de tamaño fijo.
* Inferencia asíncrona.
* Un único proceso propietario del Hailo.
* Comunicación local mediante memoria compartida.
* Métricas desde el primer prototipo.
* Ninguna optimización aceptada sin benchmark.
* Ningún overclock antes de establecer una línea base estable.
* Ningún frontend elaborado antes de terminar el motor.

P5HRT priorizará un comportamiento predecible sobre una cifra máxima de throughput obtenida en condiciones artificiales.

---

## 3. Base técnica

La documentación actual de Raspberry Pi distingue el AI Kit original, equipado con Hailo-8L, del AI HAT+, disponible con Hailo-8L o Hailo-8. La instalación recomendada actualmente utiliza Raspberry Pi OS Trixie de 64 bits y los paquetes oficiales correspondientes. En el AI Kit original debe habilitarse manualmente PCIe Gen 3 para obtener el mejor rendimiento; en el AI HAT+ esto se configura automáticamente.

HailoRT será nuestra única capa de acceso al acelerador. Proporciona la biblioteca de usuario, API C/C++, controlador PCIe, firmware y herramientas de diagnóstico. Para Hailo-8 y Hailo-8L debe utilizarse la rama específica `hailo8`, porque la rama principal actual está dirigida a generaciones posteriores.

Los modelos se entrenarán y compilarán fuera de la Raspberry. El Dataflow Compiler transforma redes compatibles en ejecutables HEF para Hailo-8 y Hailo-8L; el Model Zoo y los ejemplos oficiales servirán como referencia para cuantización y compilación.

No conviene construir el proyecto sobre el antiguo repositorio Hailo Application Code Examples: actualmente está marcado como obsoleto y remite a Hailo-Apps para los ejemplos mantenidos.

---

# Etapa 0 — Preparación y congelamiento del objetivo

## Duración orientativa

Dos a cuatro días.

## Objetivo

Conocer exactamente el hardware disponible y definir una plataforma reproducible antes de escribir el runtime.

## Trabajo

Registrar:

* modelo y cantidad de RAM de la Raspberry Pi 5;
* Hailo-8L o Hailo-8;
* tipo de placa: AI Kit, M.2 HAT+ o AI HAT+;
* versión de firmware;
* versión de HailoRT;
* versión del kernel;
* velocidad negociada del enlace PCIe;
* almacenamiento utilizado;
* refrigeración;
* fuente de alimentación;
* temperatura en reposo y bajo carga.

Instalar una Raspberry Pi OS Lite de 64 bits limpia. Instalar únicamente el stack oficial de Hailo, compiladores, CMake, Ninja, herramientas de profiling y dependencias de desarrollo.

Crear el repositorio inicial con estas áreas:

* `core`: runtime y lifecycle.
* `hailo`: integración con HailoRT.
* `ipc`: memoria compartida y señalización.
* `scheduler`: planificación de trabajos.
* `preprocess`: transformaciones CPU y NEON.
* `bench`: microbenchmarks y pruebas sostenidas.
* `tools`: diagnóstico y administración.
* `models`: manifiestos, no modelos pesados.
* `apps/homepulse`: aplicación de referencia.
* `packaging`: systemd y paquetes.
* `docs`: arquitectura y resultados.

## Primer entregable: `p5hrt-probe`

Una utilidad de línea de comandos que genera un informe reproducible con:

* información de CPU;
* frecuencia actual;
* gobernador de frecuencia;
* memoria disponible;
* temperatura;
* throttling;
* identificación del Hailo;
* firmware y driver;
* PCIe;
* modelos HEF encontrados;
* versiones de las dependencias.

El informe tendrá una salida humana y otra JSON.

## Criterio de salida

La plataforma queda congelada cuando:

* el Hailo es identificado consistentemente;
* un modelo oficial ejecuta correctamente;
* la Pi soporta una hora de carga sin throttling grave;
* se puede regenerar el informe completo con un solo comando;
* las versiones del entorno están guardadas en el repositorio.

---

# MVP 0 — Laboratorio de rendimiento

## Duración orientativa

Una a dos semanas.

## Objetivo

Medir el techo real del hardware sin introducir todavía IPC, plugins ni aplicaciones.

## Componentes

### `p5hrt-direct`

Programa C++ mínimo que:

1. abre el dispositivo;
2. carga un HEF;
3. reserva todos los buffers;
4. realiza calentamiento;
5. ejecuta inferencia síncrona;
6. ejecuta inferencia asíncrona;
7. prueba distintas cantidades de trabajos en vuelo;
8. registra resultados.

### `p5hrt-bench`

Framework de benchmark que mide:

* latencia p50, p90, p95 y p99;
* throughput sostenido;
* tiempo de preparación;
* tiempo de transferencia;
* tiempo de inferencia;
* tiempo de postprocesamiento;
* uso de CPU por núcleo;
* memoria residente;
* page faults;
* temperatura;
* frecuencia;
* cantidad de muestras descartadas;
* variación entre ejecuciones.

Debe soportar pruebas de:

* 30 segundos;
* 5 minutos;
* 60 minutos;
* carga constante;
* carga por ráfagas;
* tamaño de cola variable;
* afinidad de CPU activada y desactivada;
* preprocesamiento simulado;
* buffers fríos y calientes.

### Modelos sintéticos

Se usarán al menos tres HEF:

* modelo pequeño, para estudiar la sobrecarga del host;
* modelo mediano, para estudiar el equilibrio CPU-NPU;
* modelo pesado, para aproximarse a la saturación del Hailo.

## Experimentos obligatorios

Comparar:

* inferencia síncrona contra asíncrona;
* uno, dos, cuatro, ocho y dieciséis trabajos en vuelo;
* memoria alineada y no alineada;
* CPU libre frente a afinidad;
* governor normal frente a performance;
* PCIe Gen 2 frente a Gen 3, solo cuando el hardware permita la comparación;
* ejecución fría frente a caliente;
* refrigeración pasiva frente a activa, cuando sea posible.

## Criterio de salida

MVP 0 está terminado cuando:

* el benchmark es reproducible;
* existe una línea base versionada;
* cinco ejecuciones consecutivas muestran una variación razonablemente baja;
* se identifica la profundidad de cola óptima;
* se conoce el punto donde el preprocesamiento comienza a limitar al Hailo;
* se puede distinguir tiempo de host, cola e inferencia;
* no existen fugas de memoria durante una prueba de una hora.

Este MVP no necesita daemon. Su producto es el conocimiento cuantitativo del hardware.

---

# MVP 1 — Runtime de un modelo y un cliente

## Duración orientativa

Dos a tres semanas.

## Objetivo

Demostrar que una aplicación externa puede utilizar el Hailo mediante P5HRT sin introducir una sobrecarga significativa.

## Arquitectura

Se crearán:

* `p5hrtd`: daemon propietario del Hailo.
* `libp5hrt`: biblioteca cliente.
* `p5hrtctl`: herramienta administrativa.
* `p5hrt-bench-client`: cliente de rendimiento.

El daemon cargará un solo modelo durante el arranque. Un solo cliente podrá enviar inferencias.

## Plano de control

Se utilizará un socket Unix para:

* registrar clientes;
* consultar modelos;
* abrir una sesión;
* configurar prioridades;
* obtener métricas;
* detener o recargar el servicio.

Este socket no transportará tensores.

## Plano de datos

Los tensores viajarán mediante:

* `memfd`;
* `mmap`;
* ring buffer SPSC;
* índices atómicos;
* `eventfd` o futex para notificaciones;
* slots de tamaño fijo.

No se serializarán los tensores y no habrá protobuf, JSON, REST ni gRPC en el recorrido de inferencia.

## Runtime

El daemon implementará:

* carga del HEF;
* bindings preasignados;
* conjunto fijo de trabajos en vuelo;
* inferencia asíncrona;
* cola de entrada;
* cola de finalización;
* timestamps monotónicos;
* validación de tamaño y tipo de tensor;
* backpressure;
* cierre ordenado;
* recuperación ante muerte del cliente.

## Presupuesto de rendimiento

Los objetivos iniciales serán:

* cero asignaciones dinámicas en el camino crítico;
* cero locks globales en el caso normal;
* pérdida de throughput inferior al 10 % frente a `p5hrt-direct`;
* incremento controlado de la latencia p99;
* memoria estable durante una hora;
* resultados idénticos a la ejecución directa;
* ausencia de busy-waiting descontrolado.

Estos valores son criterios de diseño y deberán corregirse si la línea base demuestra que alguno no es razonable.

## Criterio de salida

MVP 1 termina cuando:

* un proceso cliente ejecuta inferencias mediante el daemon;
* el resultado coincide con HailoRT directo;
* el benchmark compara automáticamente ejecución directa y ejecución mediante P5HRT;
* no se realizan asignaciones después del warm-up;
* el cliente puede morir sin derribar el daemon;
* el daemon supera una prueba sostenida de una hora;
* todos los errores contienen información accionable.

En este punto ya existe un runtime mínimo utilizable.

---

# MVP 2 — Motor de streaming no visual

## Duración orientativa

Tres a cuatro semanas.

## Objetivo

Pasar de solicitudes individuales a flujos continuos de datos.

## Nuevos componentes

### API de productores

Interfaz para conectar fuentes como:

* eventos de procesos;
* paquetes o flujos de red;
* DNS;
* audio;
* archivos;
* métricas de sensores;
* telemetría de emuladores.

Cada fuente tendrá su propio ring buffer y no compartirá un mutex central con otras fuentes.

### Ventanas temporales

El runtime podrá construir tensores a partir de:

* últimas N muestras;
* intervalos temporales;
* histogramas;
* secuencias;
* matrices de eventos;
* ventanas deslizantes;
* ventanas no superpuestas.

### Preprocesamiento

Primero se implementará una versión escalar correcta. Después se agregarán kernels NEON para las operaciones que el profiler demuestre relevantes:

* normalización;
* cuantización;
* clamp;
* transposición;
* empaquetado;
* histogramas;
* convoluciones o filtros simples;
* construcción de matrices temporales.

La versión NEON deberá validarse bit a bit o con una tolerancia numérica explícita contra la versión escalar.

### Planificación

Se incorporarán tres perfiles:

* `latency`: inferencia inmediata;
* `throughput`: acumulación y máxima ocupación;
* `balanced`: adaptación según carga.

También se implementarán políticas de overflow:

* rechazar la muestra nueva;
* descartar la más antigua;
* reemplazar una muestra de baja prioridad;
* degradar la frecuencia de muestreo;
* bloquear al productor.

## Aplicación de prueba

La primera fuente será telemetría de la propia Raspberry:

* CPU;
* disco;
* red;
* cantidad de procesos;
* creación de procesos;
* memoria;
* conexiones;
* carga del sistema.

Un modelo pequeño clasificará estados como:

* reposo;
* compilación;
* descarga;
* actualización;
* transferencia;
* escaneo;
* carga intensiva;
* comportamiento desconocido.

No se busca todavía una precisión extraordinaria. El objetivo es validar un flujo completo y continuo.

## Criterio de salida

MVP 2 termina cuando:

* el runtime procesa un flujo real durante varias horas;
* las ventanas se construyen sin asignaciones;
* puede controlarse la política de pérdida;
* el preprocesamiento escalar y NEON produce resultados equivalentes;
* se distingue claramente latencia de captura, ventana, cola, inferencia y respuesta;
* el Hailo se mantiene suficientemente ocupado;
* el sistema no consume un núcleo completo esperando eventos;
* la aplicación de prueba muestra su clasificación en tiempo real.

---

# MVP 3 — Runtime multimodelo

## Duración orientativa

Tres a cuatro semanas.

## Objetivo

Permitir varias aplicaciones y modelos sin que compitan directamente por el Hailo.

## Registro de modelos

Cada modelo tendrá un manifiesto con:

* identificador;
* arquitectura Hailo requerida;
* archivo HEF;
* forma de entrada;
* forma de salida;
* formato y cuantización;
* profundidad máxima de cola;
* tamaño de batch;
* prioridad por defecto;
* plazo recomendado;
* versión;
* checksum.

## Planificador multimodelo

El scheduler deberá considerar:

* prioridad;
* deadline;
* antigüedad;
* coste estimado;
* modelo ya activo;
* cantidad de solicitudes agrupables;
* riesgo de starvation.

Inicialmente se implementará un algoritmo sencillo y determinista. No se intentará construir un planificador "inteligente" antes de tener evidencia de que es necesario.

## Nuevas capacidades

* varios clientes simultáneos;
* varios modelos;
* cuotas por cliente;
* límites de cola;
* cancelación;
* timeouts;
* recarga controlada;
* métricas por cliente y modelo;
* aislamiento de errores;
* historial de rendimiento.

## Observabilidad

El runtime expondrá:

* inferencias por segundo;
* latencia por percentil;
* ocupación de colas;
* tiempo de espera;
* descartes;
* errores;
* memoria;
* temperatura;
* frecuencia;
* estado del Hailo.

Las métricas podrán consultarse con `p5hrtctl`. Un exportador HTTP opcional podrá publicarlas fuera del camino crítico.

## Criterio de salida

MVP 3 termina cuando:

* dos o más clientes ejecutan modelos concurrentemente;
* un cliente lento no bloquea a los demás;
* las prioridades tienen un efecto medible;
* el scheduler evita starvation;
* el cambio de carga no produce crecimiento ilimitado de las colas;
* una prueba prolongada no muestra crecimiento de memoria;
* cada muestra puede seguirse desde la captura hasta el resultado;
* existe un benchmark multimodelo reproducible.

---

# Beta 1 — HomePulse

## Duración orientativa

Tres semanas.

## Objetivo

Construir la primera aplicación doméstica completa sobre P5HRT.

## Función

HomePulse observará, de forma completamente local:

* actividad de procesos;
* carga de CPU y disco;
* creación de conexiones;
* consultas DNS;
* volumen y periodicidad de tráfico;
* temperatura y throttling;
* dispositivos conocidos de la red, cuando los datos estén disponibles.

Clasificará estados generales y detectará desviaciones respecto del comportamiento habitual.

No bloqueará automáticamente nada en la primera versión. Producirá observaciones como:

* actividad normal;
* transferencia intensa;
* compilación;
* actualización del sistema;
* ráfaga de consultas DNS;
* conexión periódica;
* comportamiento poco habitual;
* modelo sin suficiente confianza.

## Interfaz

La interfaz local mostrará:

* estado actual;
* línea temporal;
* carga de CPU y Hailo;
* latencias;
* actividad detectada;
* eventos desconocidos;
* salud del dispositivo;
* comparación entre modelos.

La interfaz no participará del camino crítico. Consumirá eventos ya procesados.

## Modelo

El entrenamiento se realizará fuera de la Raspberry:

1. capturar datos domésticos propios;
2. etiquetar sesiones;
3. entrenar un modelo pequeño;
4. cuantizarlo;
5. validar pérdida de precisión;
6. compilarlo a HEF;
7. desplegarlo mediante un manifiesto firmado;
8. comparar inferencia offline y en dispositivo.

## Criterio de salida

Beta 1 termina cuando:

* HomePulse se instala sobre una Pi limpia;
* funciona automáticamente después de reiniciar;
* registra y clasifica actividad durante 24 horas;
* no requiere conexión con servicios externos;
* no almacena contenido sensible innecesario;
* permite apagar individualmente cada fuente;
* muestra métricas del runtime;
* los falsos positivos pueden marcarse desde la interfaz;
* actualizar el modelo no requiere recompilar el daemon.

---

# Beta 2 — Optimización profunda

## Duración orientativa

Dos a cuatro semanas.

## Objetivo

Optimizar únicamente los cuellos de botella demostrados en los MVP anteriores.

## Trabajo posible

Según los perfiles obtenidos:

* eliminar copias restantes;
* fusionar pasos de preprocesamiento;
* ajustar layout de memoria;
* optimizar kernels NEON;
* usar PGO;
* activar LTO;
* reducir excepciones y RTTI donde no sean necesarios;
* reducir syscalls;
* mejorar localidad de caché;
* separar datos calientes y fríos;
* revisar falsas comparticiones entre núcleos;
* reajustar afinidad;
* cambiar profundidad de colas;
* reducir frecuencia de métricas costosas;
* precalcular cuantización;
* mover transformaciones compatibles al modelo;
* estudiar aislamiento de CPU;
* estudiar huge pages solo si las mediciones justifican su complejidad.

Cada optimización deberá incluir:

1. hipótesis;
2. benchmark anterior;
3. modificación;
4. benchmark posterior;
5. efecto sobre precisión;
6. efecto sobre p99;
7. decisión de conservarla o revertirla.

## Criterio de salida

Beta 2 termina cuando:

* el profiler no muestra un cuello de botella evidente y barato de resolver;
* el runtime mantiene su rendimiento durante 24 horas;
* no existe regresión de precisión;
* los resultados se reproducen después de reinstalar;
* las optimizaciones están documentadas;
* toda optimización dudosa fue eliminada.

---

# Release Candidate — Endurecimiento

## Duración orientativa

Dos a tres semanas.

## Objetivo

Transformar el prototipo rápido en software confiable.

## Pruebas de fallos

Simular:

* cliente que muere;
* cliente que deja una solicitud incompleta;
* ring buffer lleno;
* HEF corrupto;
* modelo incompatible;
* Hailo no detectado;
* timeout de inferencia;
* daemon terminado abruptamente;
* almacenamiento lleno;
* permisos incorrectos;
* reloj ajustado;
* alta temperatura;
* pérdida temporal de una fuente;
* reinicio durante una actualización.

## Seguridad

* daemon ejecutado con el mínimo privilegio;
* usuario y grupo propios;
* socket Unix con permisos explícitos;
* separación de recolectores privilegiados;
* capabilities en lugar de root cuando sea posible;
* validación estricta de manifiestos;
* tamaños de tensores nunca controlados libremente por el cliente;
* límites de memoria y colas;
* archivos HEF verificados mediante checksum;
* ninguna escucha de red por defecto;
* logs sin contenido sensible.

## Calidad

* tests unitarios;
* tests de integración;
* pruebas de concurrencia;
* sanitizers en builds de desarrollo;
* fuzzing de manifiestos y protocolo de control;
* análisis estático;
* benchmark de regresión;
* prueba de instalación limpia;
* prueba de actualización;
* prueba de desinstalación.

## Distribución

Crear:

* paquete Debian ARM64;
* unidad systemd;
* usuario y grupo del sistema;
* configuración en `/etc`;
* datos y modelos en directorios separados;
* rotación de logs;
* script de diagnóstico;
* guía de recuperación;
* configuración por defecto segura.

## Criterio de salida

El release candidate queda aprobado cuando:

* supera una prueba de 72 horas;
* no aumenta su memoria continuamente;
* recupera o informa claramente todos los fallos ensayados;
* instalar, actualizar y desinstalar funciona;
* los benchmarks no muestran regresiones relevantes;
* HomePulse continúa funcionando aunque la interfaz esté cerrada;
* ninguna caída de un cliente derriba el runtime.

---

# Producto final — P5HRT 1.0

## Componentes

### `p5hrtd`

Daemon de inferencia y propietario exclusivo del Hailo.

### `libp5hrt`

Biblioteca C con envoltorio C++ para clientes de alto rendimiento.

### `p5hrtctl`

Administración, inspección de modelos, clientes, métricas y colas.

### `p5hrt-probe`

Diagnóstico de hardware, firmware, PCIe, temperatura y entorno.

### `p5hrt-bench`

Benchmark directo, mediante daemon, streaming y multimodelo.

### `p5hrt-model`

Validación, instalación, actualización y eliminación de paquetes de modelos.

### `p5hrt-exporter`

Exportador opcional de métricas fuera del camino crítico.

### HomePulse

Aplicación doméstica de referencia para telemetría no visual.

## Características de la versión 1.0

* inferencia asíncrona;
* uno o varios modelos;
* varios clientes;
* memoria compartida;
* buffers preasignados;
* backpressure;
* prioridades;
* deadlines;
* métricas por etapa;
* recuperación ante clientes defectuosos;
* perfiles latency, balanced y throughput;
* preprocesamiento escalar y NEON;
* instalación mediante paquete;
* servicio systemd;
* ejecución sin nube;
* benchmark reproducible;
* soporte principal para Hailo-8L;
* soporte para Hailo-8 cuando pueda probarse físicamente.

## Definición de éxito

P5HRT 1.0 estará terminado cuando:

* pueda instalarse en una Raspberry Pi limpia;
* detecte automáticamente el hardware;
* cargue un modelo compatible;
* atienda clientes sin copiar o serializar tensores innecesariamente;
* mantenga una sobrecarga pequeña respecto de HailoRT directo;
* no asigne memoria durante la inferencia normal;
* mantenga latencias estables;
* sobreviva pruebas sostenidas;
* genere benchmarks comprensibles;
* ejecute HomePulse durante varios días;
* pueda ser utilizado por una segunda aplicación sin modificar el daemon.

---

# Orden real de implementación

El orden estricto será:

1. Congelar hardware y sistema.
2. Crear `p5hrt-probe`.
3. Ejecutar un HEF mediante C++.
4. Crear el benchmark directo.
5. Medir inferencia asíncrona.
6. Reservar buffers durante el arranque.
7. Crear el daemon de un modelo.
8. Crear memoria compartida.
9. Comparar daemon contra ejecución directa.
10. Incorporar streaming.
11. Crear preprocesamiento escalar.
12. Perfilar.
13. Crear NEON solamente donde haga falta.
14. Entrenar el primer modelo no visual.
15. Incorporar varios clientes.
16. Incorporar varios modelos.
17. Crear HomePulse.
18. Ejecutar pruebas prolongadas.
19. Endurecer seguridad y recuperación.
20. Empaquetar P5HRT 1.0.

---

# Qué debe quedar fuera de la versión 1.0

Para evitar que el proyecto se vuelva infinito, se excluyen:

* compatibilidad con otras SBC;
* soporte para GPU;
* entrenamiento en la Raspberry;
* modelos generativos;
* clústeres de Raspberry Pi;
* Kubernetes;
* API pública por internet;
* ejecución distribuida;
* interfaz móvil;
* marketplace de modelos;
* scheduler basado en aprendizaje automático;
* compatibilidad con formas dinámicas;
* plugins cargados arbitrariamente;
* soporte inicial para Windows;
* abstracción sobre cualquier NPU.

P5HRT debe ser excelente en una plataforma antes de intentar ser mediocre en diez.

---

# Calendario orientativo

A ritmo de ocho a doce horas semanales:

* Mes 1: plataforma, MVP 0 y primera línea base.
* Mes 2: MVP 1 y daemon de un modelo.
* Mes 3: MVP 2 y streaming.
* Mes 4: MVP 3 y multimodelo.
* Mes 5: HomePulse y optimización profunda.
* Mes 6: hardening, empaquetado y versión 1.0.

La primera demostración interesante aparecerá en el segundo mes. El producto doméstico ya utilizable aparecerá alrededor del cuarto. Los meses restantes convierten ese prototipo en un sistema estable y defendible.
