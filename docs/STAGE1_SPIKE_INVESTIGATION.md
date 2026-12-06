# Investigación Técnica: Picos Puntuales de ~3.2 ms en Pruebas Físicas (128 y 512 Muestras)

**Fecha:** 2026-12-06  
**Hardware:** Windows x64 + Behringer UMC1820 (UMC ASIO Driver, 48 kHz, 8 entradas activas, 60 s reales)

---

## 1. Evidencia Medida

| Tamaño de Búfer | Presupuesto por Callback | Callback Máximo | XRuns | CPU Proceso | RAM |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **128 muestras** | 2,666 µs | **3,180 µs** (~3.18 ms) | **1** | 1.920% | 11.527 MB |
| **256 muestras** | 5,333 µs | **196 µs** (0.196 ms) | **0** | 0.668% | 11.543 MB |
| **512 muestras** | 10,666 µs | **3,228 µs** (~3.23 ms) | **0** | 0.726% | 11.570 MB |

---

## 2. Diagnóstico de Causa Raíz

### Qué SE DESCARTA con certeza:
1. **Sobrecarga DSP del motor de audio:** Si el pico fuera proporcional al trabajo de procesamiento por bloque, el tiempo a 512 muestras sería ~4× mayor que a 128 muestras. Sin embargo, el pico es **prácticamente idéntico en ambos casos (`3180 µs` vs `3228 µs`)**, mientras que el uso de CPU promedio es `< 2%` y a 256 muestras el máximo durante 60 segundos completos fue de apenas **`196 µs`**.
2. **Asignaciones de memoria o bloqueos en el callback RT:** Verificado en CI con `test_rt_zero_alloc` y `test_sustained_stress_stability` (**0 llamadas a `new`/`malloc`** en 45,000 callbacks consecutivos) y sin mutexes en `AudioGraph::processBlock`, `AsioBackend::handleBufferSwitch` ni `MultitrackRecorder::pushInputsRT`.
3. **Bloqueo por disco:** En la prueba de estrés no se escribe desde el hilo RT; además en grabación de 4 pistas durante 20 s el máximo fue `188 µs` con `0 Disk Drops`.

### Causas técnicas probables (explican un único evento de ~3.2 ms independiente del tamaño de búfer):
1. **Preempción del planificador de Windows / DPC / cambio de estado C-state en el hilo del driver ASIO:**
   - En `AsioBackend`, el hilo que invoca `bufferSwitch` es creado internamente por la DLL del controlador (`UMC ASIO Driver`). A diferencia de `WasapiBackend` (donde ATLAS registra explícitamente sus hilos con Windows MMCSS `AvSetMmThreadCharacteristicsW(L"Pro Audio", ...)`), actualmente ATLAS **no promueve el hilo de callback ASIO a MMCSS `Pro Audio` ni fija prioridad crítica de proceso**.
   - Una interrupción DPC de Windows (Wi-Fi, GPU, USB, Windows Defender) o una migración de núcleo (especialmente en CPUs híbridas P-core/E-core o salida de estado de ahorro energético) produce típicamente picos aislados de **2–4 ms**, exactamente en el rango observado (`~3.2 ms`), provocando 1 XRun únicamente cuando el presupuesto es menor a 3.2 ms (128 muestras = 2.66 ms), mientras pasa sin XRuns a 512 muestras (10.66 ms).
2. **Fallo de página en frío (*cold page fault*) en el primer callback (`#0`):**
   - La primera vez que el hilo RT toca el búfer de trabajo o páginas recién asignadas antes de entrar en estado estable puede introducir un retardo único al inicio del stream.

---

## 3. Acción Tomada (Sin Modificar el Motor Prematuramente)

Siguiendo la directiva estricta de **no modificar el motor ni alterar umbrales sin aislar la causa técnica**:
1. **No se modificó la lógica RT ni los umbrales de XRun** en `AsioBackend`, `AudioGraph` ni `RtTelemetry`.
2. Se añadió únicamente **telemetría lock-free de diagnóstico** en `RtTelemetry`:
   - `firstCallbackUs`: duración del primer callback (`#0`).
   - `maxCallbackIndex`: número de callback exacto donde ocurrió el pico máximo.
   - `firstXrunIndex`: número de callback del primer XRun (si ocurre).
   - `spikesOver1msCount`: cantidad total de callbacks > 1,000 µs.
3. En la próxima ejecución física en tu PC con la UMC1820:
   - Si `maxCallbackIndex == 0` -> confirma fallo de página inicial (solución quirúrgica: *pre-touch* / `VirtualLock` en `open()` antes de `start()`).
   - Si `maxCallbackIndex > 0` (mitad de sesión) -> confirma preempción del scheduler/DPC de Windows (solución quirúrgica: registro MMCSS `"Pro Audio"` único por hilo en `AsioBackend` + recomendación de perfil de energía de alto rendimiento / verificación DPC con LatencyMon).
