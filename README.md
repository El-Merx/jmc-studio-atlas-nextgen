# JMC Studio ATLAS — Nueva Generación

Estación profesional de producción musical y audiovisual multipista desarrollada desde cero en **C++20 nativo** con arquitectura modular orientada a **Windows x64** (ASIO, WASAPI, VST3 SDK 3.8+ MIT, Direct3D 11, Media Foundation, FFmpeg LGPL, Qt 6 LGPL).

## Documentación de Etapa 0
- [Investigación Tecnológica y Arquitectura](docs/00-research-and-architecture.md)
- [Inventario de Dependencias y Licencias](docs/DEPENDENCIES_AND_LICENSES.md)
- [Matriz de Validación CI vs Hardware Físico](docs/HARDWARE_VALIDATION_MATRIX.md)
- [Registros de Decisiones de Arquitectura (ADRs)](docs/ADR/)

## Compilación y Verificación del Prototipo (Etapa 0 / 1)

### Linux / CI
```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/atlas_stage1_probe
```

### Windows x64 (Visual Studio 2022 / MSVC)
```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\atlas_stage1_probe.exe
```

*(Opcional en Windows con Steinberg ASIO SDK descargado: añadir `-DATLAS_ASIO_SDK_DIR="C:/path/to/asiosdk"`)*
