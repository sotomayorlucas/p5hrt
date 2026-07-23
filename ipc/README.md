# ipc

Plano de datos entre `p5hrtd` y sus clientes: `memfd`, `mmap`, ring buffer SPSC,
índices atómicos, señalización por `eventfd` o futex y slots de tamaño fijo.

Los tensores no se serializan. Aquí no entra protobuf, JSON, REST ni gRPC.

Se implementa en **MVP 1**.
