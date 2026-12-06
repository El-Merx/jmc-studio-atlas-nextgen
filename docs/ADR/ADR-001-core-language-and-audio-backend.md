# ADR-001: Lenguaje C++20 Nativo y Backends Directos ASIO / WASAPI (sin JUCE ni Tracktion Engine)

- **Estado:** Aceptado
- **Fecha:** 2026-12-06

## Contexto
JMC Studio ATLAS requiere audio en tiempo real con baja latencia en Windows (especialmente interfaces multicanal como Behringer UMC1820 vía ASIO y dispositivos del sistema vía WASAPI), distribución comercial cerrada sin costos recurrentes obligatorios, y estrecha integración con un compositor de video Direct3D 11 de hasta 8 pistas.

## Alternativas Evaluadas
1. **JUCE 8 + Tracktion Engine:** Acelera el prototipado inicial, pero impone licencias comerciales de pago (JUCE Indie/Pro + Tracktion Engine) si el producto es cerrado y supera umbrales de ingresos, y acopla un modelo de renderizado UI/Audio propio poco óptimo para composición D3D11 multipista.
2. **PortAudio / RtAudio:** Licencias permisivas (MIT), pero añaden una capa de indirección que dificulta el control fino de drivers ASIO multicanal (selección de canales individuales, panel de control nativo, recuperación tras *ASIO reset request*, latencias separadas de entrada/salida).
3. **C++20 Nativo con `IAudioBackend` + implementaciones directas WASAPI y ASIO SDK:** Cero costos recurrentes, control determinista de memoria/hilos (`AvSetMmThreadCharacteristicsW("Pro Audio")`), y arquitectura limpia sin dependencias redundantes.

## Decisión
Adoptar **C++20 nativo** con una interfaz limpia `atlas::audio::IAudioBackend` y tres implementaciones:
- `AsioBackend` (Windows, sobre Steinberg ASIO SDK bajo acuerdo gratuito propietario para distribución comercial).
- `WasapiBackend` (Windows, modo Exclusive event-driven y modo Shared).
- `LoopbackSimBackend` (portable Linux/Windows para CI, regresión y pruebas de loopback deterministas).

## Consecuencias
- Requiere mantener ~1,500 líneas de código de integración Win32/ASIO/WASAPI, pero garantiza 100% de control sobre latencia, asignación de memoria y licenciamiento comercial.
