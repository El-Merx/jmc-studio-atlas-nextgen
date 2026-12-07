# JMC Studio ATLAS NEXTGEN — Registro de Dependencias y Licencias Comerciales

| Componente | Versión | Licencia | Enlace / Distribución | Verificación |
| :--- | :--- | :--- | :--- | :--- |
| **FFmpeg** (`libavformat`, `libavcodec`, `libavutil`, `swscale`, `swresample`) | **8.1.4** (`ffmpeg-n8.1.4-4-g49be4137df-win64-lgpl-shared-8.1.zip`) | **LGPL-2.1-or-later** (sin `--enable-gpl`, sin `libx264`, sin `ffmpeg.exe`) | Dinámico (`.dll` reemplazables en `{app}`) | SHA-256 verificado en CI: `3bdd93b78ae63c8a03a9d1c8196d134b6755d1aa24e128309443080a9d690d73` |
| **Qt 6** (`Qt6Core`, `Qt6Gui`, `Qt6Widgets`) | **6.8.x** (Windows MSVC x64) / 6.4+ (Linux) | **LGPL-3.0** | Dinámico (`windeployqt --release`) | Textos en `installer/licenses/LICENSE.LGPLv3.txt` + diálogo `Acerca de / Licencias` |
| **Steinberg VST3 SDK** | **3.8.1** | **MIT** | Interfaces C++ en `third_party/vst3sdk` | `installer/licenses/LICENSE_VST3_MIT.txt` |
| **nlohmann/json** | **3.11.3** | **MIT** | Header-only vendored (`third_party/nlohmann/json.hpp`) | `installer/licenses/LICENSE_VST3_MIT.txt` |
| **dr_libs** (`dr_wav`, `dr_flac`, `dr_mp3`) | Upstream pinned | **MIT-0 / Public Domain** | Header-only vendored (`third_party/dr_libs/`) | `installer/licenses/LICENSE_VST3_MIT.txt` |
| **Windows System APIs** (`WASAPI`, `Media Foundation`, `Direct3D 11`, `DXGI`, `WinMM`, `D3DCompiler`) | Windows 10/11 SDK | Sistema operativo Windows | Enlace dinámico a DLLs del sistema | Nativo Win32 |
| **Steinberg ASIO Interface** | ASIO 2.3 | **Steinberg ASIO Licensing Agreement** | Interfaz COM/DLL de drivers ASIO instalados | **Acción comercial obligatoria del titular:** firmar/enviar acuerdo ASIO a Steinberg antes de venta pública (`installer/licenses/STEINBERG_ASIO_NOTICE.txt`). |

## Garantías de cumplimiento
- **Cero componentes GPL o non-free** empaquetados en el instalador de Windows.
- **Cero subprocesos `ffmpeg.exe`/`ffprobe.exe` y cero `std::system()`** en la aplicación de escritorio.
- Todos los textos de licencias se instalan en `{app}\licenses\` y se muestran en el instalador (`LICENSE_COMPLIANCE.txt`) y en la interfaz (`Acerca de / Licencias`).
