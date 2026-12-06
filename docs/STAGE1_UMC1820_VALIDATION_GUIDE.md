# Guía de Validación Física Etapa 1 — Behringer UMC1820 (Windows x64)

Esta guía cubre las pruebas físicas reales en Windows x64 usando el ejecutable standalone **`atlas_stage1_diag.exe`** (compilado en GitHub Actions `windows-latest`, MSVC x64 `/MT`, UTF-8 nativo en consola Windows).

## Configuración Recomendada de Búfer (Basada en Evidencia Física UMC1820)
- **Por defecto recomendado (tracking / uso general):** **`256` muestras** (11.333 ms reportados por driver, 0 XRuns, máx 196 µs en 60 s con 8 entradas).
- **Alternativa para mezcla y procesamiento pesado:** **`512` muestras** (20.667 ms reportados por driver, 0 XRuns).
- **Selección manual disponible:** `--buffer <32|64|128|256|512|1024|2048>` (siempre validado contra el rango del driver).

---

## Pruebas Físicas Pendientes para Cierre de Etapa 1

### 1. Loopback Físico Real (Cable TRS Salida 1 -> Entrada 1)
Diferencia explícitamente la **latencia reportada por el driver** de la **latencia medida físicamente por impulso**:
```powershell
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 256 --in-ch 0,1 --out-ch 0,1 --mode loopback --duration 5 --report reporte_loopback_256.txt
```
*(Repite también con `--buffer 128` y `--buffer 512` si deseas comparar el delta físico ADC/DAC en cada tamaño.)*

### 2. Aislamiento de Canales, Integridad WAV y Paridad del Máster
Conecta una única fuente (micrófono/línea) únicamente a **Input 1** (dejando los demás sin señal o con ganancia al mínimo) y ejecuta:
```powershell
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 256 --in-ch 0,1,2,3 --out-ch 0,1 --mode channel-isolation --duration 10 --report reporte_isolation_256.txt
```
**Qué verifica automáticamente:**
- Graba 4 WAV independientes (`atlas_take_ch1.wav`..`ch4.wav`), los vuelve a leer desde disco, mide el nivel pico/RMS de cada canal para comprobar **aislamiento 1:1 sin sangrado interno**, renderiza el máster unificado y comprueba la paridad PCM (`max_abs_diff`).

### 3. Overdub Real con Compensación de Latencia y Paridad PCM
Reproduce una pista de referencia con impulsos/clics mientras graba simultáneamente la entrada física y aplica la compensación de latencia:
```powershell
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 256 --in-ch 0,1 --out-ch 0,1 --mode overdub --bpm 120 --count-in 1 --duration 15 --report reporte_overdub_256.txt
```

### 4. Diagnóstico de Índice de Picos (~3.2 ms a 128 y 512 muestras)
La nueva telemetría reporta `FirstCallbackUs`, `MaxCallbackIdx`, `FirstXrunIdx` y `Spikes>1ms` para identificar si el pico ocurre en el arranque (`#0`) o por interrupción de Windows a mitad de sesión:
```powershell
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 128 --in-ch 0,1,2,3,4,5,6,7 --out-ch 0,1 --mode stress --duration 60 --report reporte_stress_128_diag.txt
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 512 --in-ch 0,1,2,3,4,5,6,7 --out-ch 0,1 --mode stress --duration 60 --report reporte_stress_512_diag.txt
```

### 5. WASAPI Full-Duplex (Shared y Exclusive)
```powershell
.\atlas_stage1_diag.exe --backend wasapi-shared --sr 48000 --buffer 256 --mode monitor --duration 15 --report reporte_wasapi_shared.txt
.\atlas_stage1_diag.exe --backend wasapi-exclusive --sr 48000 --buffer 256 --mode monitor --duration 15 --report reporte_wasapi_exclusive.txt
```

### 6. Recuperación y Reapertura del Dispositivo (ASIO)
Ejecuta ciclos repetidos de apertura/arranque/parada/cierre y supervisa `hasResetRequest()`:
```powershell
.\atlas_stage1_diag.exe --backend asio --device "UMC" --sr 48000 --buffer 256 --in-ch 0,1 --out-ch 0,1 --mode recovery --duration 10 --report reporte_recovery_asio.txt
```
