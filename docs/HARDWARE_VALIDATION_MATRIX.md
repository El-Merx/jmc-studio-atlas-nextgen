# Matriz de Validación y Control de Calidad (CI vs Hardware Físico)

De acuerdo con la **Sección 11** (*"No inventes resultados ni confundas compilación exitosa con funcionamiento satisfactorio. Si no dispones del hardware o los plugins necesarios, identifica expresamente las pruebas pendientes"*), toda validación en JMC Studio ATLAS se clasifica en:

1. **Verificación Automatizada (CI Windows x64 MSVC + Ubuntu x64 GCC):** Pruebas deterministas, sin hardware físico, reproducibles en cada commit.
2. **Validación Física en Hardware Real (Windows x64 + Behringer UMC1820):** Pruebas ejecutadas en el equipo de estudio real.

---

## 1. Verificación Automatizada (CI — Windows x64 MSVC + Linux GCC 13.3)

| Prueba / Criterio | Entorno | Estado | Evidencia / Ubicación |
| :--- | :--- | :--- | :--- |
| Compilación C++20 limpia con warnings estrictos (`/W4` / `-Wall -Wextra -Wpedantic`) | Win x64 MSVC + Linux GCC | **PASS** (0 warnings) | `CMakeLists.txt` |
| Integridad lock-free de `SpscRingBuffer` bajo concurrencia | Win + Linux CI | **PASS** (250,000 items sin pérdida) | `tests/test_spsc_ring_buffer.cpp` |
| Cero asignaciones dinámicas (`new`/`malloc`) en `AudioGraph::processBlock` | Win + Linux CI | **PASS** (0 allocs en 100 bloques RT) | `tests/test_rt_zero_alloc.cpp` |
| Compensación de latencia (PDC) exacta a nivel de muestra en ramas paralelas | Win + Linux CI | **PASS** (cancelación de fase 0 muestras, 0 vs 512) | `tests/test_pdc_alignment.cpp` |
| Paridad bit-a-bit (PCM) entre máster en tiempo real y exportación offline | Win + Linux CI | **PASS** (`max_abs_diff = 0.000e+00`, RT 64 vs Offline 256) | `tests/test_rt_vs_offline_pcm_parity.cpp` |
| Medición de latencia round-trip por impulso (loopback simulado) | Win + Linux CI | **PASS** (290/290 muestras exactas) | `tests/test_loopback_latency.cpp` |
| Metrónomo sample-accurate, conteo previo (4/4), cambio de compás (4/4 -> 3/4) y Tap Tempo | Win + Linux CI | **PASS** (96,000 muestras exactas, 120 -> 150 BPM) | `tests/test_metronome_tap_tempo.cpp` |
| Grabación multipista simultánea (8 canales) + Overdub con compensación de latencia | Win + Linux CI | **PASS** (8 pistas, 0 drops, error = 0 muestras) | `tests/test_multitrack_overdub_compensation.cpp` |
| Estabilidad sostenida 60 s (45,000 callbacks RT @ 48 kHz / 64 muestras, 8 pistas + DSP + PDC + disco) | Win + Linux CI | **PASS** (0 allocs RT, 0 XRuns, 0 drops, avg 15.23 µs / p99 60 µs, DSP 1.14%, RAM 8.22->8.33 MB) | `tests/test_sustained_stress_stability.cpp` |
| Aislamiento de 10 canales, lectura WAV y paridad del máster unificado | Win + Linux CI | **PASS** (0 crosstalk en 10 canales, paridad PCM exacta) | `tests/test_channel_isolation_and_wav_parity.cpp` |
| Recuperación y reapertura repetida de dispositivo tras reset | Win + Linux CI | **PASS** (5 ciclos `open/start/stop/close` + reset limpio) | `tests/test_device_recovery_and_reopen.cpp` |
| Importación/exportación MIDI SMF Type 1 (pistas, canales, CC, tempo/compás) + Cuantización Piano Roll | Win + Linux CI | **PASS** (round-trip exacto, 4/4 -> 3/4, 120 -> 140 BPM) | `tests/test_midi_smf_roundtrip.cpp` |
| MIDI Piano + Drums VSTi (0 allocs RT, modo Tracking Baja Latencia y paridad PCM RT vs Offline) | Win + Linux CI | **PASS** (0 allocs RT, bypass reportado, `max_abs_diff = 0`) | `tests/test_midi_vsti_and_offline_parity.cpp` |
| Host VST3 SDK 3.8.1 (MIT) con plugins `.vst3` reales compilados (`AtlasRefGainDelay` + `AtlasRefSynth`), 128-sample PDC, automatización, `IBStream`, síntesis MIDI, paridad RT vs Offline y cuarentena de corruptos | Win + Linux CI | **PASS** (2 plugins reales escaneados y procesados + corrupto aislado) | `tests/test_vst3_host_and_scanner.cpp`, `plugins/reference-vst3/` |
| Los 7 efectos DSP nativos JMC SIGNAL FX (bypass inicial, presets, PDC Limiter 64 muestras, 0 allocs RT) | Win + Linux CI | **PASS** (0 allocs RT, techo `-1 dBFS` verificado) | `tests/test_jmc_signal_fx_chain.cpp` |
| Mezclador unificado (Audio + MIDI VSTi + JMC FX + Bus Aux Reverb + Automatización + Colas + Paridad PCM) | Win + Linux CI | **PASS** (`max_abs_diff = 0`, colas preservadas 60,000 frames) | `tests/test_mixer_buses_sends_automation_export.cpp` |
| Guardado atómico (`.atlasproj`) y recuperación de proyectos (pistas, ruteo físico, clips WAV, MIDI, FX, VST3 + `IBStream`, automatización) | Win + Linux CI | **PASS** (restauración completa verificada) | `tests/test_project_save_load_recovery.cpp` |
| Motor audiovisual real (plantillas 1–8 en 16:9/9:16, 8 tomas, color por clip, proxies reales, deriva A/V, DXGI/MF, sin fotogramas sintéticos) | Win + Linux CI | **PASS** (8 tomas + detección real CPU/RAM/GPU) | `tests/test_video_compositor_and_sync.cpp` |
| Exportador Unificado Audio-First (WAV/MP4 por streaming pipe sin temporales `.rgba` con colas) | Win + Linux CI | **PASS** (72,000 frames con cola de reverb verificada) | `tests/test_unified_audio_video_export.cpp` |
| Controlador de sesión multicanal (8 IN / 4 OUT, grabación mono+estéreo, auto-inserción de tomas compensadas, mutaciones RT-safe) | Win + Linux CI | **PASS** (8x4 canales, 0 races bajo carga RT) | `tests/test_session_controller_multichannel_record_overdub.cpp` |
| Exportación MP4 real end-to-end (2 videos reales con movimiento + VST3 Synth + VST3 FX + JMC FX + automatización + decodificación de vuelta con FFprobe/FFmpeg) | Win + Linux CI | **PASS** (1920x1080 video móvil + audio no silencioso, completo y rango) | `tests/test_unified_mp4_end_to_end.cpp` |
| Flujos GUI CANVAS (`Qt6::Test` offscreen sobre 9 espacios, alta de pistas, audio, MIDI, VST3 real + persistencia, exportación) | Win + Linux CI | **PASS** (interacciones GUI reales verificadas) | `tests/test_canvas_ui_workflows.cpp` |
| Instalador Windows x64 (`JMCStudioAtlas_Setup_x64.exe` con Qt 6 + FFmpeg LGPL empaquetado): instalación silenciosa -> `--smoke-test` -> desinstalación silenciosa | Win x64 CI | **PASS** (verificado en CI Windows) | `installer/atlas_setup.iss`, `.github/workflows/ci.yml` |

---

## 2. Resultados Físicos Confirmados — Etapa 1 (Windows x64 + Behringer UMC1820)

- **Hardware probado:** Behringer UMC1820 con controlador **UMC ASIO Driver** oficial en Windows x64.
- **Canales ASIO disponibles en la configuración probada:** 10 entradas / 12 salidas.
- **Configuración recomendada establecida:** **256 muestras** (por defecto para tracking/uso general) y **512 muestras** (alternativa para mezcla/procesamiento pesado), manteniendo selección manual de todos los tamaños de búfer compatibles.

| Prueba Física Ejecutada | Configuración | Latencia Reportada por Driver | XRuns | Callback Máximo | CPU / RAM | Estado |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| Detección ASIO + WASAPI e inicialización COM ABI | UMC1820 ASIO (10 IN / 12 OUT) + WASAPI | N/A | N/A | N/A | N/A | **PASS (Físico)** |
| Monitorización en vivo (15 s) | ASIO @ 48 kHz | Reportada por driver | **0** | **52 µs** | Clipping: 0 | **PASS (Físico)** |
| Grabación multipista 4 pistas (20 s) + 4 WAV + Máster unificado | ASIO @ 48 kHz | Reportada por driver | **0** | **188 µs** | Disk Drops: 0 | **PASS (Físico)** |
| Estabilidad sostenida 60 s (8 entradas activas) | ASIO @ 48 kHz / **128 muestras** | **6.667 ms** *(driver, no loopback)* | **1** | **3180 µs** *(pico puntual ~3.2 ms)* | CPU 1.920% / RAM 11.527 MB | **OBSERVADO (1 XRun — ver investigación)** |
| Estabilidad sostenida 60 s (8 entradas activas) | ASIO @ 48 kHz / **256 muestras** *(Recomendado)* | **11.333 ms** *(driver, no loopback)* | **0** | **196 µs** | CPU 0.668% / RAM 11.543 MB | **PASS (Físico)** |
| Estabilidad sostenida 60 s (8 entradas activas) | ASIO @ 48 kHz / **512 muestras** *(Mezcla pesada)* | **20.667 ms** *(driver, no loopback)* | **0** | **3228 µs** *(pico puntual ~3.2 ms)* | CPU 0.726% / RAM 11.570 MB | **PASS (Físico — pico en investigación)** |

> **Nota sobre latencia:** Las cifras de 6.667 ms, 11.333 ms y 20.667 ms corresponden exclusivamente a la **latencia reportada por el controlador ASIO**, NO a la latencia física medida mediante cable loopback (pendiente de ejecución).  
> **Nota sobre picos de ~3.2 ms:** Ver análisis técnico completo en [STAGE1_SPIKE_INVESTIGATION.md](STAGE1_SPIKE_INVESTIGATION.md).

---

## 3. Verificaciones Físicas Pendientes (NO aprobadas aún)

### Etapa 1 — Pendientes antes de cierre definitivo de validación física
| Prueba Física Pendiente | Hardware / Condición | Criterio de Aceptación |
| :--- | :--- | :--- |
| Medición de latencia real por **cable loopback físico** (Salida 1 -> Entrada 1) | Windows x64 + Behringer UMC1820 (`--mode loopback`) | Medición exacta en muestras/ms y cálculo del delta real ADC/DAC frente a la latencia reportada por el driver. |
| Verificación física de **precisión de overdub**, **aislamiento de canales**, **reproducción auditiva de los WAV** y **paridad del máster** | Windows x64 + Behringer UMC1820 (`--mode overdub` / `--mode channel-isolation`) | Error de alineación <= 1 muestra tras compensación; cero sangrado interno entre canales; WAVs reproducibles sin clics y máster fiel. |
| Identificación del índice de callback de los picos de ~3.2 ms (callback `#0` vs interrupción OS/DPC a mitad de sesión) | Windows x64 + Behringer UMC1820 (nueva telemetría `FirstCallbackUs`, `MaxCallbackIdx`, `Spikes>1ms`) | Confirmar causa raíz física antes de aplicar cualquier cambio al hilo RT de ASIO. |
| **WASAPI full-duplex** (Shared y Exclusive) | Windows x64 (`--backend wasapi-shared` / `wasapi-exclusive`) | Captura + reproducción simultánea estable sin bloqueos ni ruido de búfer. |
| **Recuperación del dispositivo** tras cambio de configuración / desconexión / `kAsioResetRequest` | Windows x64 + Behringer UMC1820 (`--mode recovery`) | Reapertura limpia sin crashes ni fugas de recursos. |

### Etapas 2 a 6 — Pendientes (fuera de alcance hasta aprobar cierre de Etapa 1)
| Etapa | Prueba Física Pendiente | Hardware / Software Requerido |
| :--- | :--- | :--- |
| **Etapa 2** | Carga, UI nativa `HWND`, automatización y audio real de VST3 | **MANTRA**, **iZotope Ozone**, VSTi Piano y VSTi Batería en Windows |
| **Etapa 3** | Comparación PCM y prueba auditiva de sesión de referencia completa vs DAW de referencia | Windows x64 + DAW de referencia (Studio One / REAPER) |
| **Etapa 4** | Captura y reproducción sincronizada de 4 y 8 tomas (incluyendo **OBS Virtual Camera** y **SCRCPY**) | Windows x64 + Cámaras + GPU **NVIDIA (NVENC/NVDEC)** / **Intel (QSV)** |
| **Etapa 6** | Instalación limpia con `Setup.exe` x64 y recuperación tras cierre forzado | Windows 10/11 x64 limpio |
