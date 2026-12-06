# Inventario de Dependencias, Licencias Verificadas y Viabilidad Comercial — JMC Studio ATLAS

> **Verificación oficial realizada:** 2026-12-06 contra documentación oficial de Steinberg, FFmpeg y Qt.  
> **Conclusión de viabilidad comercial:** **VIABLE** para distribución comercial de código cerrado sin costos recurrentes obligatorios ni royalties por unidad vendida, cumpliendo las obligaciones documentadas abajo.

| Componente | Uso en ATLAS | Licencia Oficial Verificada | Costo Comercial | Fuente Oficial Verificada | Obligaciones de Cumplimiento | Etapa |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **C++20 STL / Windows SDK (WASAPI, MMCSS, Direct3D 11, DXGI, Media Foundation, COM)** | Núcleo, audio Windows, video GPU, captura | Licencia estándar de Windows SDK / MSVC | \$0 | Microsoft Windows SDK EULA | Ninguna restricción comercial; enlace estático `/MT` o redistribuible estándar `vc_redist`. | Etapa 0 / 1 / 4 |
| **Steinberg ASIO** | Driver ASIO multicanal en Windows (ej. Behringer UMC1820) | **Licencia Propietaria Gratuita de Steinberg** (alternativa GPLv3 descartada para producto comercial cerrado) | \$0 (sin royalties ni pagos recurrentes) | https://www.steinberg.net/developers/prorietary-sdk/ | **Obligatorio antes de distribución comercial pública:** firmar y enviar el *Steinberg ASIO Licensing Agreement* gratuito; no redistribuir cabeceras del ASIO SDK en repositorios públicos; seguir guías de uso de marca si se muestra el logotipo ASIO. | Etapa 1 |
| **Steinberg VST3 SDK (>= 3.8.0)** | Host VST3 e instrumentos virtuales | **MIT License** (vigente desde oct 2025) | \$0 (uso y distribución comercial ilimitados, sin divulgar código fuente) | https://www.steinberg.net/developers/vstsdk/ | Incluir aviso de copyright MIT (`Copyright (c) 2025 Steinberg Media Technologies GmbH`) y texto de licencia MIT en el producto. Uso del logotipo VST opcional sujeto a guías de marca Steinberg. | Etapa 2 |
| **FFmpeg (compilación LGPL estricta)** | Demux/Mux MP4, decodificación/codificación HW (NVENC/NVDEC, QSV, AMF) | **LGPL v2.1+** (compilado **sin** `--enable-gpl` y **sin** `--enable-nonfree`) | \$0 | https://www.ffmpeg.org/legal.html | Enlace **dinámico** (`.dll`) sin renombrar ofuscando nombres; publicar el código fuente exacto + flags de compilación de FFmpeg junto al descargable; mención LGPL en "Acerca de" y EULA; no incluir `libx264`/`libx265` GPL. *(Nota: evaluar licenciamiento de patentes H.264/AAC vía encoders del sistema operativo Windows Media Foundation / hardware GPU o Cisco OpenH264).* | Etapa 4 |
| **Cisco OpenH264** | Fallback de codificación H.264 por CPU sin GPL | **BSD 2-Clause** | \$0 | https://www.openh264.org/ | Incluir aviso BSD 2-Clause (el binario oficial distribuido por Cisco incluye cobertura de patentes MPEG LA). | Etapa 4 |
| **Qt 6 (Core, Gui, Widgets, Quick, ShaderTools)** | Interfaz profesional CANVAS | **LGPL v3** | \$0 | https://www.qt.io/development/open-source-lgpl-obligations | Enlace **dinámico** (`.dll`), incluir texto LGPLv3, ofrecer código fuente de la versión exacta de Qt utilizada y no enlazar módulos exclusivamente GPL/Comerciales. | Etapa 5 |
| **SQLite 3** | Índice de plugins, caché de proyectos y recuperación | **Dominio Público** | \$0 | https://www.sqlite.org/copyright.html | Ninguna restricción. | Etapa 2 / 3 |
| **nlohmann/json** | Serialización de proyectos y presets | **MIT** | \$0 | https://github.com/nlohmann/json | Incluir aviso de copyright MIT. | Etapa 2 / 3 |
| **Inno Setup** | Instalador `Setup.exe` Windows x64 | **Inno Setup License** (permisiva comercial gratuita) | \$0 | https://jrsoftware.org/files/is/license.txt | Ninguna restricción comercial. | Etapa 6 |

## Tecnologías Descartadas
- **JUCE 8:** Requiere suscripción (\$40–\$175/mes) o licencia perpetua (\$800–\$3,500) para software comercial cerrado con ingresos > \$20,000 USD/año.
- **Tracktion Engine:** Requiere licencia comercial adicional además de JUCE.
- **FFmpeg GPL (`libx264` / `libx265`):** Incompatible con distribución comercial de código cerrado.
