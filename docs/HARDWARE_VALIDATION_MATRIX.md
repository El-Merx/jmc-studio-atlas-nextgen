# JMC Studio ATLAS NEXTGEN — Lista Consolidada de Validaciones Físicas Obligatorias (Sesión Única)

> **Transparencia técnica:** Las 33 pruebas automatizadas (ASan+UBSan, ThreadSanitizer, QtTest, 8x1080p sintético, LoopbackSim 256/512 y smoke test del instalador en Windows CI) están verificadas en entornos virtuales/CI. Las siguientes pruebas requieren hardware físico o plugins comerciales con licencia y **no se han simulado ni marcado como ejecutadas físicamente**.

Ejecuta esta lista en **una sola sesión** sobre Windows 10/11 x64 tras instalar `JMCStudioAtlas_NEXTGEN_Setup_x64.exe`:

## 1. Instalación Limpia y Seguridad de Rutas
- [ ] Instalar `JMCStudioAtlas_NEXTGEN_Setup_x64.exe` en `C:\Program Files\JMC Studio\ATLAS NextGen` (carpeta de solo lectura para usuario estándar).
- [ ] Verificar asociación doble clic en un archivo `.atlasproj`.
- [ ] Confirmar que grabaciones, proxies y exportaciones se guardan en `Documentos\JMC Studio ATLAS\` y `%LOCALAPPDATA%\JMC Studio ATLAS\`.

## 2. Interfaz de Audio Behringer UMC1820 (ASIO & WASAPI)
- [ ] **ASIO (256 muestras @ 48 kHz, recomendado inicial):** Abrir UMC1820 ASIO, verificar detección de canales físicos (hasta 18 IN / 20 OUT), abrir Panel ASIO y cambiar manualmente a **512 muestras** comprobando recuperación automática sin reinicio ni XRuns.
- [ ] **Loopback físico + Monitorización + Count-In:** Conectar cable físico Out 1 -> In 1, ejecutar `atlas_stage1_diag.exe --backend asio` (y grabar 2 tomas overdub con pre-cuenta de 1 compás en la UI), confirmar alineación de muestra y aislamiento estricto de pistas mono.
- [ ] **Salidas múltiples (Out 1-2 / Out 3-4):** Asignar Master a `Out 1-2` y Cue Bus + Metrónomo a `Out 3-4` (auriculares) y confirmar separación física.
- [ ] **WASAPI Exclusive y Shared:** Abrir dispositivos separados de Entrada/Salida en WASAPI, verificar reproducción/grabación y desconexión en caliente USB (recuperación limpia).

## 3. Plugins Comerciales VST3 / VSTi y MIDI Físico
- [ ] **Escaneo VST3:** Ejecutar `"Escanear VST3 (Async)"` en la pestaña *Plugins VST3* con tu carpeta `C:\Program Files\Common Files\VST3`.
- [ ] **iZotope Ozone (dual-componente + latencia dinámica):** Insertar en Master/Pista, abrir editor nativo (`Abrir UI VST3`), ajustar módulos (Maximizer/IRC), cerrar ventana (confirmar 0 crashes), guardar/reabrir proyecto y exportar WAV/MP4.
- [ ] **MANTRA / VSTi comerciales:** Cargar en pista MIDI, abrir UI nativa (`Abrir UI VSTi`), tocar con controlador MIDI físico USB (verificar CC64 Sustain y Pitch Bend), grabar toma MIDI y confirmar fidelidad en exportación.

## 4. Cámaras Físicas, OBS Virtual Camera, SCRCPY y Aceleración GPU
- [ ] **Múltiples cámaras (Slots 1..8):** Asignar en *Grabación & I/O* al menos una cámara USB física, OBS Virtual Camera y una ventana SCRCPY (`hwnd:...`), verificar orientación/colores correctos (NV12/YUY2/RGB32) y grabar audio+video simultáneos en MP4.
- [ ] **GPU D3D11 + 4 y 8 videos reales 1080p:** Importar 4 y 8 clips reales 1080p en *Timeline & Video*, verificar badge `Compositor activo: Direct3D 11 HLSL (GPU)`, medir FPS de vista previa fluida, VRAM en *Sistema* y exportar MP4 1080p verificando uso de encoder hardware (`h264_nvenc` / `h264_qsv` / `h264_amf`) y sincronización A/V.

## 5. Cumplimiento Comercial Pre-Distribución
- [ ] Firmar y enviar el **Steinberg ASIO Licensing Agreement** a Steinberg Media Technologies GmbH antes de la distribución comercial pública (`licenses\STEINBERG_ASIO_NOTICE.txt`).
