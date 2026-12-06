# JMC Studio ATLAS (Next-Gen) — Etapa 0: Investigación Tecnológica y Arquitectura

> **Estado:** Etapa 0 (Investigación, Comparativa, Licencias y Prototipo Arquitectónico)  
> **Plataforma objetivo principal:** Windows 10/11 x64 (con núcleo portable C++20 verificable en CI Linux/Windows)  
> **Principio rector:** El audio en tiempo real tiene prioridad absoluta. La interfaz gráfica, el video y el almacenamiento nunca bloquean el hilo crítico de audio.

---

## 1. Estudio de Arquitecturas de Referencia (DAW y NLE Profesionales)

Para evitar reinventar soluciones inferiores y adoptar patrones probados en producción comercial, se analizaron las arquitecturas de siete referentes de la industria:

| Referente | Fortaleza arquitectónica clave | Patrón adoptado en ATLAS |
| :--- | :--- | :--- |
| **PreSonus Studio One** | *Dropout Protection* (doble búfer: *Device Block Size* bajo para monitorización en vivo y *Process Block Size* mayor para pistas en reproducción), flujo de ventana única unificada. | Arquitectura dual-buffer para modo **Baja Latencia (Tracking)** vs **Máxima Calidad (Mix)**, con aviso explícito al usuario si algún plugin supera el umbral de latencia y se puentea temporalmente. |
| **Steinberg Cubase / Nuendo** | *ASIO-Guard*, motor de compensación dinámica de latencia (PDC) total en envíos y buses, estándar VST3 nativo con *sample-accurate automation* y silenciamiento inteligente (*silence flags*). | Motor VST3 nativo sobre **Steinberg VST3 SDK 3.8+ (MIT)**, grafo DAG con PDC completo en pistas, buses y envíos, y reloj maestro basado en muestras de audio. |
| **Cockos REAPER** | Motor C++ ultra-ligero sin capas pesadas, *Anticipative FX Processing* multi-hilo, ruteo flexible sin restricciones arbitrarias, estabilidad extrema y binario compacto. | Núcleo en **C++20 nativo**, sin runtimes pesados ni puentes interpretados; grafo de mezcla plano compilado a plan de ejecución secuencial/paralelo sin asignaciones de memoria en tiempo real. |
| **Ableton Live** | Fluidez en producción MIDI, warping/tempo map, integración inmediata entre vista de sesión y arreglo, latencia predecible en interpretación en vivo. | Mapa de tempo y compases maestro desacoplado de la línea de video; motor MIDI con timestamp en muestras dentro del bloque de audio. |
| **Bitwig Studio** | Aislamiento de fallos (*plug-in sandboxing* fuera de proceso) y separación estricta entre proceso de UI, motor de audio y workers de plugins. | Escaneo de plugins **siempre fuera de proceso** (`atlas-plugin-scanner.exe`) y soporte arquitectónico para ejecución aislada (*sandbox worker*) de plugins VST3 inestables sin tumbar la sesión. |
| **DaVinci Resolve** | Pipeline de video GPU-first (decodificación por hardware, composición en VRAM, corrección de color en shaders), UI profesional basada en Qt 6 con viewport GPU dedicado. | Pipeline audiovisual independiente sobre **Direct3D 11 + Media Foundation + FFmpeg (LGPL)**, proxies adaptativos sin tocar originales y sincronización esclava del reloj de audio. |
| **CapCut** | Previsualización instantánea con proxies agresivos, plantillas multipantalla y flujos rápidos para 16:9 y 9:16. | Plantillas nativas de 1, 2, 3, 4, 5, 6 y 8 cuadros (16:9 y 9:16) ejecutadas directamente en un compositor GPU de un solo paso. |

---

## 2. Evaluación Comparativa de Motores, Frameworks y Bibliotecas

Se evaluaron las principales tecnologías bajo seis criterios: **rendimiento real-time**, **estabilidad**, **compatibilidad Windows**, **mantenibilidad**, **complejidad** y **licencia comercial sin costos recurrentes obligatorios**.

### 2.1 Framework de Audio y DAW

| Tecnología | Licencia | Costo comercial | Pros | Contras / Riesgos | Decisión |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **JUCE 8** | GPLv3 o Comercial (EULA) | \$40/mes (\$800 perp.) Indie; \$175/mes (\$3500 perp.) Pro | Ecosistema maduro, wrappers ASIO/WASAPI/VST3 listos. | **Costo comercial obligatorio** si el código es cerrado y supera ingresos Starter (\$20k); acopla UI propia basada en CPU/Direct2D que choca con un compositor de video D3D11 de 8 pistas. | **Descartado** como dependencia troncal por licencia/costo y acoplamiento UI. |
| **Tracktion Engine** | GPLv3 o Comercial | Licencia comercial adicional + requiere licencia JUCE | Motor DAW completo listo para usar. | Doble barrera de licencias comerciales (Tracktion + JUCE); difícil adaptar su grafo para sincronización estrecha con un compositor de video multipista propio. | **Descartado** por licencias y rigidez arquitectónica. |
| **PortAudio** | MIT | \$0 | Muy maduro, soporta WASAPI y ASIO (si se compila con ASIO SDK), C puro. | Capa intermedia adicional; control limitado sobre peculiaridades de drivers ASIO multicanal (ej. Behringer UMC1820, buffers nativos, reset requests, control panel). | **Opcional/Secundario** (no necesario frente a backend nativo directo). |
| **RtAudio** | MIT-like | \$0 | Simple, C++. | Mismas limitaciones de abstracción sobre ASIO multicanal y WASAPI Exclusive/Event-driven. | **Descartado** en favor de drivers nativos directos. |
| **Backend Nativo C++20 (WASAPI + Steinberg ASIO SDK)** | Propio + Windows SDK + ASIO SDK (Acuerdo Steinberg gratuito) | \$0 recurrentes | Control total del ciclo de callbacks, hilos MMCSS (`Pro Audio`), selección individual de canales físicos (18x20 en UMC1820), latencia mínima real y reporte exacto de latencia de driver. | Requiere implementar ~1,500 líneas de código de bajo nivel bien probadas y firmar el acuerdo gratuito de distribución de Steinberg ASIO SDK. | **SELECCIONADO** |

### 2.2 Host VST3 e Instrumentos Virtuales

| Tecnología | Licencia | Costo comercial | Evaluación | Decisión |
| :--- | :--- | :--- | :--- | :--- |
| **Steinberg VST3 SDK 3.8+** | **MIT** (desde oct 2025) | \$0, sin royalties ni acuerdos obligatorios | Estándar oficial de la industria. Compatibilidad directa con plugins modernos (MANTRA, iZotope Ozone, pianos y baterías VSTi). Incluye interfaces `IComponent`, `IAudioProcessor`, `IEditController`, `IPlugView` (HWND nativo Windows) y soporte oficial de PDC (`getLatencySamples()`). | **SELECCIONADO** |
| **CLAP** | MIT | \$0 | Excelente diseño técnico, pero aún minoritario frente a VST3 en plugins comerciales (Ozone, etc.). | **Fase futura opcional** (la interfaz `IPluginInstance` permite añadirlo sin refactorizar el motor). |

### 2.3 Motor Audiovisual, Captura y Exportación

| Tecnología | Licencia | Costo comercial | Evaluación | Decisión |
| :--- | :--- | :--- | :--- | :--- |
| **FFmpeg (DLLs compiladas en modo LGPL v2.1+)** | LGPL v2.1+ (sin `--enable-gpl` ni `--enable-nonfree`) | \$0 (cumpliendo enlace dinámico y aviso LGPL) | Decodificación/muxing universal (MP4, WAV, FLAC, H.264/HEVC). Soporta **NVDEC/NVENC** (headers MIT de NVIDIA), **Intel QSV**, **AMD AMF** y **OpenH264 (BSD)** o **Media Foundation H.264** en CPU/GPU sin requerir libx264 (GPL). | **SELECCIONADO** |
| **Windows Media Foundation (MF)** | Windows SDK | \$0 | API nativa de Windows para captura de cámaras físicas, **OBS Virtual Camera** y flujos virtuales (**SCRCPY** vía virtual cam o captura directa de ventana/DXGI Desktop Duplication). | **SELECCIONADO** |
| **Direct3D 11 + DXGI** | Windows SDK | \$0 | Interoperabilidad cero-copia (*zero-copy*) con Media Foundation, NVDEC/D3D11VA, QSV y composición simultánea de 8 streams 1080p en shaders HLSL con corrección de color por clip. | **SELECCIONADO** |

### 2.4 Interfaz Gráfica Profesional (CANVAS)

| Tecnología | Licencia | Costo comercial | Evaluación | Decisión |
| :--- | :--- | :--- | :--- | :--- |
| **Qt 6 (Widgets / Qt Quick con RHI D3D11) enlazado dinámicamente** | LGPLv3 | \$0 (cumpliendo enlace dinámico de DLLs Qt) | Probado en **DaVinci Resolve**, **Cubase/Dorico (parcial)** y suites de ingeniería. Soporte maduro de docking, HiDPI, accesibilidad, atajos, hospedaje de ventanas nativas `HWND` para editores VST3 y renderizado acelerado D3D11 para el lienzo de video y formas de onda. | **SELECCIONADO (Opción primaria)** |
| **Dear ImGui + D3D11** | MIT | \$0 | Ultra-rápido para herramientas técnicas y paneles de diagnóstico, cero restricciones LGPL. Menos maduro en accesibilidad/texto complejo/IME que Qt 6. | **Útil para prototipos tempranos y overlay de telemetría/diagnóstico**. |
| **WebView2 / Electron** | MIT / Windows | \$0 | Alto consumo de RAM, GC impredecible, latencia visual en medidores de 60/120 Hz y complejidad para incrustar `HWND` de plugins VST3. | **Descartado** para la interfaz principal. |

---

## 3. Arquitectura Modular de JMC Studio ATLAS

El sistema se divide en **9 módulos desacoplados** con fronteras estrictas de hilos y propiedad de memoria:

```mermaid
flowchart TB
    subgraph UI["UI Thread (Qt 6 + D3D11 RHI — CANVAS)"]
        CANVAS["CANVAS Workspace\n(Arranger, Mixer, Piano Roll, Video, Export)"]
        VST_GUI["VST3 Native Editors (HWND)"]
    end

    subgraph SYNC["Sistema de Sincronización Centralizado"]
        CLOCK["Master Sample Clock\n(Fuente única de verdad: muestras de audio)"]
        TEMPO["Tempo & Time Signature Map"]
    end

    subgraph AUDIO["Audio RT Thread (MMCSS Pro Audio — Prioridad Máxima)"]
        BACKEND["Audio Backend\n(ASIO / WASAPI Exclusive)"]
        GRAPH["Unified Audio Graph\n(Tracks -> FX -> Buses -> Sends -> Master + PDC)"]
        DSP["JMC SIGNAL FX (DSP Nativo)\nEQ, Comp, Rev, Delay, Gate, De-esser, Limiter"]
        VST_RT["VST3 Audio Processors\n(In-process o Sandbox IPC)"]
        MIDI_RT["MIDI Engine\n(Sample-accurate events)"]
    end

    subgraph IO["Background Worker Threads"]
        DISK["Lock-Free Disk Streaming & Non-Destructive Recorder"]
        SCAN["Out-of-Process Plugin Scanner"]
        PROJ["Project & Recovery Manager (SQLite/JSON + WAL)"]
    end

    subgraph VIDEO["Video Engine (GPU D3D11 + Decode/Capture Threads)"]
        CAP["Capture Manager\n(Media Foundation / OBS Virtual Cam / SCRCPY)"]
        DEC["HW Decode & Proxy Cache\n(D3D11VA / NVDEC / QSV)"]
        COMP["GPU Compositor (HLSL)\n1-8 cuadros, 16:9 / 9:16, Color FX"]
        EXP["Unified Exporter\n1) Offline Audio Master -> 2) GPU/CPU MP4 Mux"]
    end

    CANVAS <-->|"Lock-Free SPSC Queues\n(Comandos / Telemetría)"| GRAPH
    CLOCK --> GRAPH
    CLOCK -->|"Timestamp en muestras\n(Esclavo con compensación de deriva)"| COMP
    BACKEND <--> GRAPH
    GRAPH <--> DSP
    GRAPH <--> VST_RT
    MIDI_RT --> GRAPH
    GRAPH <-->|"SPSC Ring Buffers\n(Cero alloc / Cero locks)"| DISK
    CAP --> COMP
    DEC --> COMP
    GRAPH -->|"Mismo Grafo Exacto\n(Modo Offline)"| EXP
    COMP --> EXP
```

### 3.1 Reglas de Oro de Tiempo Real (RT-Safety)
Dentro del callback crítico de audio (`AudioGraph::processBlock`) están **estrictamente prohibidos**:
1. Asignaciones o liberaciones de memoria dinámica (`new`, `delete`, `malloc`, `free`, crecimiento de `std::vector` o `std::string`).
2. Mutexes, semáforos, `std::condition_variable` o cualquier operación bloqueante.
3. Llamadas al sistema de archivos, red, registro de Windows o APIs de interfaz gráfica.
4. Excepciones C++ no acotadas o llamadas a `std::cout`/logging síncrono.

Toda comunicación entre el hilo de audio y el resto del sistema ocurre mediante:
- **Colas Lock-Free SPSC** (Single-Producer Single-Consumer) preasignadas.
- **Intercambio atómico de snapshots** (*double/triple buffering* o punteros atómicos con recolección diferida en hilo no-RT) para cambios estructurales del grafo (añadir pista, reordenar FX, cambiar ruteo).
- **Atomics relajados/acquire-release** para telemetría (picos RMS/Peak, XRuns, carga de CPU del callback, posición del reloj maestro).

### 3.2 Garantía de Fidelidad del Máster (Exportación Unificada)
Para cumplir el requisito crítico de la Sección 8:
- Existe **una única implementación** del grafo de procesamiento (`atlas::graph::AudioGraph`).
- En **tiempo real**, el backend ASIO/WASAPI invoca `graph.processBlock(ctx)` con el tamaño de bloque del dispositivo.
- En **exportación offline**, el `OfflineMasterRenderer` invoca exactamente el mismo `graph.processBlock(ctx)` (con el mismo orden topológico, los mismos parámetros automatizados, el mismo PDC, las mismas instancias DSP y VST3 en modo offline `kOffline` cuando el plugin lo soporta, o en tiempo real cuando el plugin lo requiere), dejando correr las colas de reverb/delay hasta decaer por debajo del umbral configurable (ej. -96 dBFS) o hasta el rango seleccionado.
- El flujo de exportación MP4 es estrictamente en dos pasos acoplados:
  1. Generar el archivo maestro PCM (`master_export.wav` 32-bit float / 24-bit) directamente desde `AudioGraph`.
  2. Componer y codificar el video (1080p 30/60 FPS vía NVENC / QSV / AMF o fallback CPU OpenH264) multiplexando la pista sonora maestra generada en el paso 1 (AAC 320 kbps o PCM según perfil). **Nunca se reconstruye la mezcla de audio en una ruta paralela.**

---

## 4. Estructura del Repositorio

```text
jmc-studio-atlas-nextgen/
├── CMakeLists.txt                  # Build system C++20 multiplataforma (Windows MSVC + Linux CI)
├── .github/workflows/ci.yml        # CI automático en Windows x64 y Ubuntu x64
├── docs/
│   ├── 00-research-and-architecture.md
│   ├── DEPENDENCIES_AND_LICENSES.md
│   ├── HARDWARE_VALIDATION_MATRIX.md
│   └── ADR/                        # Architecture Decision Records
├── engine/
│   ├── core/                       # Reloj maestro, SPSC ring buffers, RT alloc guard, telemetría
│   ├── audio/                      # IAudioBackend, WASAPI (Win32), ASIO adapter (Win32), Loopback sim
│   ├── dsp/                        # JMC SIGNAL FX (EQ, Comp, Gate, De-esser, Reverb, Delay, Limiter)
│   ├── graph/                      # Grafo unificado DAG, PDC, automatización, render offline
│   ├── midi/                       # (Etapa 2) Motor MIDI, SMF import/export, tempo map
│   ├── vst3/                       # (Etapa 2) Host VST3 SDK 3.8+ (MIT) y scanner out-of-process
│   ├── video/                      # (Etapa 4) Media Foundation, D3D11 compositor, FFmpeg LGPL
│   └── project/                    # (Etapa 3-5) Persistencia no destructiva y recuperación crash-safe
├── apps/
│   ├── atlas-stage1-cli/           # Prototipo funcional Etapa 0/1 (audio, loopback, WAV, paridad PCM)
│   └── atlas-desktop/              # (Etapa 5) Aplicación CANVAS Qt 6 + D3D11
├── tests/                          # Pruebas unitarias, RT-safety, PDC y paridad PCM reproducibles
└── installer/                      # (Etapa 6) Empaquetado Setup.exe Windows x64 (Inno Setup / WiX)
```

---

## 5. Registro de Riesgos y Mitigaciones

| Riesgo | Impacto | Mitigación |
| :--- | :--- | :--- |
| **Plugins VST3 defectuosos o con fugas de memoria** (ej. crashes al escanear o abrir UI) | Alto | Escaneo obligatorio fuera de proceso con lista negra/cuarentena automática; arquitectura preparada para hosting aislado (*sandbox worker*) por plugin. |
| **Deriva temporal entre reloj de audio (ASIO) y cámaras (OBS/SCRCPY/USB)** | Alto | El reloj de audio (muestras) es el único maestro. Cada fuente de captura registra timestamp QPC + calibración por dispositivo y aplica resincronización suave (drop/dup de fotogramas controlado, nunca estirando el reloj de audio). |
| **Incompatibilidad de licencias GPL en distribución comercial** | Crítico | Prohibido enlazar estáticamente librerías GPL/LGPL o usar x264 GPL. FFmpeg y Qt 6 se distribuyen como DLLs LGPL con cumplimiento documental completo; VST3 SDK 3.8+ es MIT; ASIO SDK usa el acuerdo gratuito propietario de Steinberg. |
| **Falsos positivos de validación sin hardware real** | Alto | Matriz explícita (`HARDWARE_VALIDATION_MATRIX.md`) que separa pruebas automatizadas en CI de pruebas físicas obligatorias en Windows con Behringer UMC1820, plugins comerciales y GPU real. |

---

## 6. Hoja de Ruta y Criterios de Aceptación por Etapa

- **Etapa 0 (Actual):** Investigación, comparativa, licencias, ADRs, estructura del repo y primer prototipo compilable con verificación de RT-safety, PDC y paridad PCM.
- **Etapa 1 — Audio Nativo:** Grabación/reproducción real ASIO (UMC1820) y WASAPI en Windows, monitorización de baja latencia, medición de latencia por loopback físico, 0 XRuns en sesión de estrés documentada.
- **Etapa 2 — VST3 y MIDI:** Escaneo seguro, carga de VST3/VSTi (validación de piano, batería, MANTRA y Ozone), ventanas nativas `HWND`, automatización, grabación y reproducción MIDI.
- **Etapa 3 — Mezcla y Exportación:** Grafo completo con buses/envíos, los 7 efectos JMC SIGNAL FX reales, PDC dinámico y paridad PCM verificada entre reproducción en vivo y exportación offline WAV.
- **Etapa 4 — Producción Audiovisual:** Captura de hasta 8 fuentes (incluyendo OBS Virtual Camera y SCRCPY), compositor GPU D3D11 (1-8 cuadros, 16:9 y 9:16), proxies adaptativos y exportación MP4 con el máster de audio unificado.
- **Etapa 5 — Interfaz Profesional (CANVAS):** Integración completa de los 9 espacios de trabajo en Qt 6 + D3D11 sin controles simulados ni desconectados.
- **Etapa 6 — Integración y Entrega:** Sesión de referencia completa, benchmark frente a DAW de referencia, recuperación tras fallos e instalador `Setup.exe` Windows x64.
