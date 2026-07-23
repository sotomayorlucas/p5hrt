# preprocess

Construcción de tensores a partir de ventanas temporales: normalización,
cuantización, clamp, transposición, empaquetado, histogramas y matrices de
eventos.

Primero la versión escalar correcta. Los kernels NEON llegan solo donde el
profiler demuestre que hacen falta, y deben validarse contra la versión escalar
bit a bit o con una tolerancia numérica explícita.

Se implementa en **MVP 2**.
