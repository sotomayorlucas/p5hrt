"""Contrato compartido con el runtime C++ para el modelo de telemetría.

Estos valores DEBEN coincidir con apps/homepulse/telemetry_model.hpp y con
stream/telemetry.hpp: el modelo se entrena sobre la misma representación que ve
en inferencia (features en crudo * FEATURE_SCALE, recortadas a [0,1]), así que
cualquier desajuste aquí rompe la clasificación en el dispositivo.
"""

WINDOW_SAMPLES = 64
FEATURE_COUNT = 16
CLASSES = 8

# Orden de las features = enum TelemetryFeature (stream/telemetry.hpp).
FEATURE_NAMES = [
    "cpu_busy", "cpu_user", "cpu_system", "cpu_iowait",
    "load1", "mem_used",
    "disk_read", "disk_write",
    "net_rx", "net_tx",
    "proc_count", "fork_rate", "ctxt_rate", "procs_running",
    "tcp_conn", "thermal",
]

# Escala por feature para normalizar a ~[0,1] (telemetry_model.hpp kFeatureScale).
FEATURE_SCALE = [
    1.0 / 100.0,        # cpu_busy   (0-100 %)
    1.0 / 100.0,        # cpu_user
    1.0 / 100.0,        # cpu_system
    1.0 / 100.0,        # cpu_iowait
    1.0 / 8.0,          # load1      (~2x nucleos)
    1.0 / 100.0,        # mem_used
    1.0 / 100000000.0,  # disk_read  (~100 MB/s)
    1.0 / 100000000.0,  # disk_write
    1.0 / 100000000.0,  # net_rx
    1.0 / 100000000.0,  # net_tx
    1.0 / 1000.0,       # proc_count
    1.0 / 500.0,        # fork_rate
    1.0 / 100000.0,     # ctxt_rate
    1.0 / 16.0,         # procs_running
    1.0 / 2000.0,       # tcp_conn
    1.0 / 100.0,        # thermal
]

# Estados = kStateNames (telemetry_model.hpp), en el mismo orden.
STATE_NAMES = [
    "reposo", "compilacion", "descarga", "actualizacion",
    "transferencia", "escaneo", "carga_intensiva", "desconocido",
]

assert len(FEATURE_NAMES) == FEATURE_COUNT
assert len(FEATURE_SCALE) == FEATURE_COUNT
assert len(STATE_NAMES) == CLASSES
