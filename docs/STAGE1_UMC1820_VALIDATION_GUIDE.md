# Guía de Validación Física Etapa 1 — Behringer UMC1820 (Windows x64)

Esta guía permite ejecutar las pruebas físicas reales de la **Etapa 1** en Windows x64 utilizando el ejecutable standalone **`atlas_stage1_diag.exe`** (compilado en GitHub Actions `windows-latest` con MSVC x64 y runtime estático, sin dependencias externas).

## 1. Dónde obtener `atlas_stage1_diag.exe`
1. Abre el repositorio en GitHub: `https://github.com/El-Merx/jmc-studio-atlas-nextgen/actions`
2. Entra en la ejecución más reciente del workflow **ATLAS Stage 1 CI & Windows x64 Diagnostic Build** (en estado verde).
3. En la sección **Artifacts**, descarga **`atlas-stage1-diag-windows-x64.zip`** y descomprímelo en una carpeta local (por ejemplo `C:\ATLAS_Stage1_Test\`).

*(Si prefieres compilarlo localmente en Windows con Visual Studio 2022: `cmake -S . -B build -A x64 && cmake --build build --config Release` -> `build\Release\atlas_stage1_diag.exe`.)*

---

## 2. Pruebas Físicas Paso a Paso (PowerShell o CMD)

Abre PowerShell en la carpeta donde descomprimiste `atlas_stage1_diag.exe` con tu **Behringer UMC1820** conectada y su driver oficial **UMC ASIO Driver** instalado.

### Prueba 1 — Detección de drivers ASIO, WASAPI y canales (18 IN / 20 OUT)
```powershell
.\atlas_stage1_diag.exe --list
```
**Qué verificar:**
- Debe aparecer tu driver `UMC ASIO Driver` con `18 IN / 20 OUT`, los nombres de canales físicos y el rango de búferes/frecuencias soportados.
- Deben aparecer también tus dispositivos `[OUT]` y `[IN]` de WASAPI.

### Prueba 2 — Diagnóstico de latencia y panel de control ASIO
```powershell
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 128 --in-ch 0,1,2,3 --out-ch 0,1 --mode probe
```
*(Añade `--control-panel` si deseas abrir el panel nativo de Behringer UMC para fijar el tamaño de búfer en 64 o 128 muestras.)*

**Qué verificar:**
- Muestra el desglose exacto: `Driver In / Out`, `Engine Buffer`, `Plugin PDC` y `Latencia Total` en muestras y milisegundos.

### Prueba 3 — Medición de latencia real por Loopback físico (Cable Salida 1 -> Entrada 1)
1. Conecta un cable TRS balanceado de **Main Out 1 (o Line Out 1)** a **Input 1** de la UMC1820.
2. Baja el potenciómetro de auriculares/monitores y ajusta la ganancia de Input 1 al ~40–50% (sin clipear).
3. Ejecuta:
```powershell
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 128 --in-ch 0,1 --out-ch 0,1 --mode loopback --duration 5 --report reporte_loopback_umc1820.txt
```
**Qué verificar:**
- `Loopback Detect : SI`
- `Loopback Medido`: muestras reales round-trip y milisegundos.
- `Delta vs Driver`: diferencia física real (conversores ADC/DAC) respecto a lo reportado por el driver ASIO.

### Prueba 4 — Monitorización de baja latencia (desconecta el cable de loopback antes)
```powershell
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 128 --in-ch 0,1 --out-ch 0,1 --mode monitor --duration 15 --report reporte_monitor_umc1820.txt
```
**Qué verificar:**
- Audio limpio en auriculares/monitores, `XRuns : 0`, `Callback Max` muy por debajo del presupuesto (`2666 us` a 128 muestras / 48 kHz).

### Prueba 5 — Grabación multipista no destructiva + Metrónomo + Conteo previo + Máster unificado
```powershell
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 128 --in-ch 0,1,2,3 --out-ch 0,1 --mode record --bpm 120 --count-in 1 --duration 20 --report reporte_record_umc1820.txt
```
**Qué verificar:**
- Escucharás 1 compás de conteo previo (4 clics) y luego grabará simultáneamente 4 pistas independientes (`atlas_take_ch1.wav` .. `atlas_take_ch4.wav`) + el máster unificado compensado (`atlas_stage1_unified_master.wav`).
- `Disk Drops : 0` y `XRuns : 0`.

### Prueba 6 — Estabilidad sostenida (5 minutos continuos a 48 kHz / 128 muestras)
```powershell
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 128 --in-ch 0,1,2,3,4,5,6,7 --out-ch 0,1 --mode stress --duration 300 --report reporte_stress_5min_umc1820.txt
```
**Qué verificar:**
- `XRuns : 0`, `Disk Drops : 0`, RAM estable sin crecimiento y tiempos `Avg / P99 / Max` documentados en `reporte_stress_5min_umc1820.txt`.

### Prueba 7 — Validación WASAPI Full-Duplex (Shared y Exclusive)
```powershell
.\atlas_stage1_diag.exe --backend wasapi-shared --sr 48000 --buffer 256 --mode monitor --duration 10 --report reporte_wasapi_shared.txt
.\atlas_stage1_diag.exe --backend wasapi-exclusive --sr 48000 --buffer 128 --mode monitor --duration 10 --report reporte_wasapi_exclusive.txt
```

---

## 3. Criterio de Aprobación Física
Compárteme el contenido de los archivos `reporte_*.txt` generados en tu equipo Windows con la UMC1820 para registrar las métricas físicas reales en `docs/HARDWARE_VALIDATION_MATRIX.md` antes de pasar a la **Etapa 2 (VST3 y MIDI)**.
