# Beta 2 — línea base oficial y cierre

Hito formal: tag **`beta-2`** @ `5c6793b`. Todo medido en el dispositivo
(Raspberry Pi 5 · BCM2712 · 4× A76 @ 2.4 GHz · Hailo-8L · PCIe Gen3 x1 ·
HailoRT 4.23 · sin overclock · sin contenedores en producción).

## Línea base oficial

| métrica | valor | notas |
|---|---|---|
| **Descartes de frames IPC** | **0** | `failed=0` y `overflow=0` en todos los escenarios de estrés, hasta ×28.9 de inflación de p99. El scheduler nunca cae. |
| Clasificador · latencia aislada | **p50 450 / p99 561 µs** | telemetry-dual, in-flight 1, solo. Device 441 µs. Techo ~2150 fps. |
| Clasificador · en producción | **p50 451 / p99 3851 µs** | con cron + anomaly concurrentes. p50 plano; el tail es contención puntual. 0 fallos. |
| RSS del daemon | **16.6 MB** | 5 modelos cargados. **Sin fuga**: plano en soak de 24 h y 100 churns de sesión. Clientes ~4 MB c/u. |
| Ocupación del NPU | **0.5 % @ 10 Hz** | 99.5 % ocioso en el workload nominal. Techo ~2200 inf/s (modelo diminuto). |
| Separabilidad del autoencoder | **×47.8** | MSE anómalo/normal con datos reales (×4.7 sintético). Detecta novedad a 52 σ. |
| Térmica | ~59–70 °C | según carga; sin overclock. |

## El arco de Beta 2

- **100× gratis** — ×229 MACs → ×1.27 latencia Hailo (la latencia es coste fijo).
- **Injerto espectral** — clasificador dual tiempo+espectro: 92.7 % → 100 %.
- **Sensor por jitter** — reconoce la carga por la distribución de latencia: 95.4 % (azar 33 %).
- **Cron/GC en la NPU** — FFT-como-conv de ventana larga: resuelve 0.033 / 0.083 Hz.
- **Autoencoder de novedad** — entrenado en datos reales: ×47.8, detecta a 52 σ.
- **Auto-rollback en caliente** — dual → v1 sin reiniciar (mismo PID).
- **Warden closed-loop** — detectar → atribuir (Goertzel por-PID) → aislar (cgroup); advisor por defecto.
- **Prioridad de scheduler** — p99 bajo modelo de fondo: ×9.4 → ×3.75.
- **Fairness por cliente** — cap del glotón del mismo modelo: +40 % throughput del crítico.
- **Visibilidad total** — todo el lazo cerrado en el panel web, con alertas.

## Hoja de ruta a Release Candidate

1. **Captura completa de los 5 modos restantes** (descarga, actualización,
   transferencia, escaneo, desconocido) para el dataset final del autoencoder y
   del clasificador. Hoy el AE real solo conoce 3 modos → su "normal" es estrecho.
2. **Automatización del empaquetado nativo** — paquete `.deb` con las unidades
   systemd preconfiguradas, en vez del `install.sh` funcional actual. Sin contenedores.
3. **Ajuste opcional del kernel** — `isolcpus` / `taskset` para aislar el core de
   despacho del daemon. Los escenarios +cpu del arnés mostraron que el tail lo
   gobierna el scheduler del SO, no HailoRT; esto ataca ese confounder.
