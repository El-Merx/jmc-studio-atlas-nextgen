# Inventario de Dependencias y Licencias — JMC Studio ATLAS

Este documento registra todas las dependencias seleccionadas para **JMC Studio ATLAS**, garantizando compatibilidad con **distribución comercial de código cerrado sin costos recurrentes obligatorios**.

| Componente | Uso en ATLAS | Licencia | Costo comercial | Obligaciones de cumplimiento | Etapa de integración |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **C++20 STL / Windows SDK (WASAPI, Direct3D 11, DXGI, Media Foundation, WinMM/MIDI)** | Núcleo, audio Windows, video GPU, captura | Licencia estándar de Windows SDK / compilador | \$0 | Distribución estándar de runtime MSVC (`vc_redist`). | Etapa 0 / 1 / 4 |
| **Steinberg VST3 SDK (>= 3.8.0)** | Host VST3 e instrumentos virtuales | **MIT License** (desde oct 2025) | \$0 | Incluir texto de licencia y copyright de Steinberg en documentación / "Acerca de". | Etapa 2 |
| **Steinberg ASIO SDK** | Driver ASIO profesional (ej. Behringer UMC1820) | **Propietaria gratuita de Steinberg** (alternativa GPLv3 descartada para uso comercial cerrado) | \$0 | Firmar y enviar el *Steinberg ASIO Licensing Agreement* antes de distribuir binarios públicos; no redistribuir las cabeceras del SDK en repositorios públicos. | Etapa 1 |
| **FFmpeg (build LGPL estricta)** | Demux/Mux MP4, codecs HW (NVENC/NVDEC, QSV, AMF) y fallback CPU (OpenH264) | **LGPL v2.1+** (sin `--enable-gpl`, sin `--enable-nonfree`) | \$0 | Enlace **dinámico** (`.dll`), incluir texto LGPL, ofrecer código fuente de la versión exacta de FFmpeg usada y permitir al usuario reemplazar las DLLs. | Etapa 4 |
| **Cisco OpenH264** | Fallback de codificación H.264 por CPU sin GPL (x264) | **BSD 2-Clause** (binario oficial Cisco con cobertura de patentes H.264 o descarga en primer uso) | \$0 | Incluir aviso BSD 2-Clause. | Etapa 4 |
| **Qt 6 (Core, Gui, Widgets, Quick, ShaderTools)** | Interfaz profesional CANVAS | **LGPL v3** | \$0 | Enlace **dinámico** (`.dll`), incluir texto LGPLv3, ofrecer código fuente de la versión de Qt utilizada y no usar módulos exclusivamente GPL/Comerciales (ej. Qt Charts GPL). | Etapa 5 |
| **SQLite 3** | Índice de plugins, caché de proyectos y registro de recuperación | **Dominio Público** | \$0 | Ninguna restricción. | Etapa 2 / 3 |
| **nlohmann/json** | Serialización legible de metadatos de proyecto y presets | **MIT** | \$0 | Incluir aviso de copyright MIT. | Etapa 2 / 3 |
| **Inno Setup** (herramienta de build) | Generación del instalador `Setup.exe` Windows x64 | **Inno Setup License (permisiva, uso comercial gratuito)** | \$0 | Ninguna restricción comercial. | Etapa 6 |

## Tecnologías Explícitamente Descartadas por Licencia o Acoplamiento
- **JUCE 8:** Requiere suscripción o licencia perpetua comercial para software propietario con ingresos > \$20,000 USD/año.
- **Tracktion Engine:** Requiere licencia comercial adicional sobre JUCE.
- **FFmpeg GPL (`libx264` / `libx265`):** Contamina el binario con GPL si se enlaza; sustituido por FFmpeg LGPL + NVENC/QSV/AMF + OpenH264/Media Foundation.
