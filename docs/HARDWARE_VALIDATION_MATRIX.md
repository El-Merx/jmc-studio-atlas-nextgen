# Matriz de Validación y Control de Calidad (CI vs Hardware Físico)

De acuerdo con la **Sección 11** (*"No inventes resultados ni confundas compilación exitosa con funcionamiento satisfactorio. Si no dispones del hardware o los plugins necesarios, identifica expresamente las pruebas pendientes"*), toda validación en JMC Studio ATLAS se clasifica en dos niveles estrictos:

1. **Verificación Automatizada (CI / Entorno actual Linux x64 + GitHub Actions Windows x64):** Pruebas deterministas, sin hardware físico, reproducibles en cada commit.
2. **Validación Física en Hardware Real (Windows 10/11 x64):** Pruebas obligatorias en la máquina de estudio antes de aprobar los hitos de Etapa 1 a Etapa 6.

---

## Estado Actual — Etapa 0 / Prototipo de Núcleo

| Prueba / Criterio | Tipo | Estado | Evidencia / Ubicación |
| :--- | :--- | :--- | :--- |
| Compilación C++20 limpia con warnings estrictos (`-Wall -Wextra -Wpedantic`) | Automatizada (Linux GCC 13.3 + Win CI) | **PASS** (0 warnings) | `CMakeLists.txt` |
| Integridad lock-free de `SpscRingBuffer` bajo concurrencia | Automatizada | **PASS** (250,000 items sin pérdida) | `tests/test_spsc_ring_buffer.cpp` |
| Cero asignaciones dinámicas (`new`/`malloc`) dentro de `AudioGraph::processBlock` | Automatizada | **PASS** (0 allocs en 100 bloques RT) | `tests/test_rt_zero_alloc.cpp` |
| Compensación de latencia (PDC) exacta a nivel de muestra en ramas paralelas | Automatizada | **PASS** (cancelación de fase 0 muestras, 0 vs 512) | `tests/test_pdc_alignment.cpp` |
| Paridad bit-a-bit (PCM) entre máster en tiempo real y exportación offline | Automatizada | **PASS** (`max_abs_diff = 0.000e+00`, RT 64 vs Offline 256) | `tests/test_rt_vs_offline_pcm_parity.cpp` |
| Medición de latencia round-trip por impulso (loopback simulado) | Automatizada | **PASS** (290/290 muestras exactas) | `tests/test_loopback_latency.cpp` |
| Grabación no destructiva vía anillo lock-free a WAV 32-bit float | Automatizada | **PASS** (48,000 frames, 0 drops, 0 XRuns, max 128 us / 2666 us) | `apps/atlas-stage1-cli` |
| Metrónomo sample-accurate, conteo previo (4/4), cambio de compás (4/4 -> 3/4) y Tap Tempo | Automatizada | **PASS** (96,000 muestras exactas, 120 -> 150 BPM) | `tests/test_metronome_tap_tempo.cpp` |
| Grabación multipista simultánea (8 canales) + Overdub con compensación de latencia | Automatizada | **PASS** (8 pistas, 0 drops, error de alineación = 0 muestras) | `tests/test_multitrack_overdub_compensation.cpp` |
| Estabilidad sostenida 60 s (45,000 callbacks RT @ 48 kHz / 64 muestras, 8 pistas + DSP + PDC + disco) | Automatizada | **PASS** (0 allocs RT, 0 XRuns, 0 drops, avg 15.23 us / p99 60 us, DSP 1.14%, RAM 8.22->8.33 MB) | `tests/test_sustained_stress_stability.cpp` |

---

## Pruebas Físicas Pendientes en Windows x64 (No ejecutables en este entorno Linux)

| Etapa | Prueba Física Pendiente | Hardware / Software Requerido | Criterio de Aceptación |
| :--- | :--- | :--- | :--- |
| **Etapa 1** | Latencia round-trip real por cable loopback físico (Salida 1 -> Entrada 1) | Windows x64 + **Behringer UMC1820** (driver ASIO nativo) | Error de compensación de grabación <= 1 muestra; desglose exacto de latencia de driver, motor y ADC/DAC. |
| **Etapa 1** | Selección independiente de los 18 canales de entrada y 20 de salida + grabación multipista simultánea | Windows x64 + Behringer UMC1820 | 0 XRuns en sesión continua de 30 min a 48 kHz / 128 muestras. |
| **Etapa 1** | WASAPI Exclusive y Shared con interfaces integradas y USB | Windows x64 | Conmutación limpia sin bloqueos ni ruido de buffer. |
| **Etapa 2** | Carga, UI nativa `HWND`, automatización y audio real de VST3 | **MANTRA**, **iZotope Ozone**, VSTi Piano y VSTi Batería en Windows | Sin crashes, PDC exacto reportado y compensado, guardado/restauración de estado binario idéntico. |
| **Etapa 3** | Comparación PCM y prueba auditiva de sesión de referencia completa vs DAW de referencia | Windows x64 + DAW de referencia (Studio One / REAPER) | Correspondencia PCM dentro de tolerancia justificada (nulo en DSP determinista); CPU/XRuns comparables. |
| **Etapa 4** | Captura y reproducción sincronizada de 4 y 8 tomas (incluyendo **OBS Virtual Camera** y **SCRCPY**) | Windows x64 + Cámaras + GPU **NVIDIA (NVENC/NVDEC)** / **Intel (QSV)** | 0 fotogramas perdidos sostenidos en 4 tomas 1080p30; desfase A/V < 10 ms tras calibración por palmada. |
| **Etapa 6** | Instalación limpia y desinstalación con `Setup.exe` x64 y recuperación tras cierre forzado | Windows 10/11 x64 limpio | Instalación sin dependencias faltantes; proyecto recuperado sin pérdida de tomas grabadas. |
