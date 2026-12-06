# ADR-002: Host VST3 sobre Steinberg VST3 SDK 3.8+ (MIT) y Aislamiento de Fallos

- **Estado:** Aceptado
- **Fecha:** 2026-12-06

## Contexto
ATLAS debe alojar efectos e instrumentos VST3 profesionales (pianos, baterías, MANTRA, iZotope Ozone) con interfaces nativas, automatización, PDC dinámico y protección frente a plugins defectuosos, sin restricciones de licencia incompatibles con distribución comercial.

## Decisión
1. Integrar el **Steinberg VST3 SDK >= 3.8.0**, liberado bajo **licencia MIT** desde octubre de 2025, eliminando cualquier barrera GPL o acuerdo propietario para VST3.
2. Ejecutar el **escaneo de plugins siempre en un proceso separado** (`atlas-plugin-scanner.exe`) con timeout y registro de cuarentena en SQLite para evitar que un plugin corrupto bloquee el arranque de ATLAS.
3. Diseñar la interfaz interna `IPluginProcessor` para soportar tanto hosting **in-process** (mínima latencia de llamada en modo tracking) como hosting **out-of-process sandbox** (aislamiento de crashes vía memoria compartida + eventos Win32 para plugins marcados como inestables).

## Consecuencias
- Compatibilidad total con el estándar VST3 oficial y cero regalías.
- Estabilidad de sesión similar a Bitwig Studio al aislar el escaneo y permitir sandboxing selectivo.
