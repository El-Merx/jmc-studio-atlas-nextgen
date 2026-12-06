# ADR-004: Pipeline Audiovisual Direct3D 11 + Media Foundation + FFmpeg LGPL e Interfaz Qt 6 (CANVAS)

- **Estado:** Aceptado
- **Fecha:** 2026-12-06

## Contexto
ATLAS debe capturar y reproducir hasta 8 tomas audiovisuales sincronizadas (incluyendo cámaras físicas, OBS Virtual Camera y SCRCPY) en plantillas 16:9 y 9:16 con corrección de color por clip, sin competir con el hilo de audio y cumpliendo requisitos de licencia comercial.

## Decisión
1. **Captura en Windows:** Windows Media Foundation (`IMFSourceReader`) para webcams físicas y OBS Virtual Camera, complementado con captura DXGI Desktop Duplication / virtual cam para SCRCPY.
2. **Composición GPU:** Direct3D 11 con shaders HLSL dedicados para composición de 1–8 cuadros, recorte/escala/posición y corrección de color por clip en VRAM (zero-copy desde D3D11VA/NVDEC/QSV).
3. **Decodificación / Codificación y Muxing:** FFmpeg compilado estrictamente bajo **LGPL v2.1+** (enlazado dinámicamente como DLLs, sin componentes GPL), habilitando aceleración hardware NVENC/QSV/AMF y fallback CPU OpenH264 (BSD) / Media Foundation.
4. **Interfaz CANVAS:** Qt 6 (LGPL v3, enlazado dinámicamente como DLLs) con viewport D3D11 embebido y alojamiento nativo de ventanas `HWND` para editores VST3.

## Consecuencias
- Rendimiento gráfico de nivel NLE (DaVinci Resolve) con cumplimiento estricto de licencias LGPL sin costos recurrentes.
- El reloj de video permanece siempre esclavo del `SampleClock` del motor de audio.
