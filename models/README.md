# models

Manifiestos de modelos y el registro que los carga. Los HEF pesan y no se
versionan; los manifiestos los describen.

- `manifest.hpp` / `Registry` — cada modelo se describe con un manifiesto (texto
  `clave = valor`): identificador, arquitectura, HEF, forma, cuantización,
  profundidad de cola, batch, prioridad por defecto, plazo, versión y checksum.
  Parseo, validación y checksum (FNV-1a del HEF) son lógica pura, sin el Hailo.
  El registro carga los `*.manifest` de un directorio y rechaza ids duplicados
  sin que un manifiesto roto tumbe al resto.
- `telemetry/` — el clasificador de telemetría de HomePulse: `build_onnx.py` y
  `compile.sh` lo generan y compilan a HEF con el Dataflow Compiler;
  `telemetry.manifest` lo describe.

El checksum de un manifiesto desplegado lo rellena `p5hrt-model` (pendiente)
contra el HEF concreto al empaquetar; en el ejemplo va a 0, que solo exige que
el fichero exista.
