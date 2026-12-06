# ADR-003: Grafo Único de Audio para Reproducción en Tiempo Real y Exportación Unificada del Máster

- **Estado:** Aceptado
- **Fecha:** 2026-12-06

## Contexto
Uno de los fallos más graves en editores híbridos audio/video es reconstruir la mezcla de audio durante la exportación mediante una ruta alternativa (por ejemplo, filtros `amix` de FFmpeg), lo que omite instrumentos VSTi, automatizaciones, envíos, colas de reverb o compensación de latencia (PDC).

## Decisión
1. Implementar **un único grafo de procesamiento** (`atlas::graph::AudioGraph`) que ejecuta pistas de audio, instrumentos virtuales, JMC SIGNAL FX, plugins VST3, automatizaciones, buses, envíos, PDC y canal máster.
2. En exportación (WAV o MP4), `OfflineMasterRenderer` impulsa exactamente el mismo `AudioGraph::processBlock()` en modo determinista offline (con alternativa en tiempo real si algún plugin externo no soporta render offline) y genera primero el archivo maestro PCM completo (incluyendo colas de efectos).
3. El exportador MP4 únicamente multiplexa esa pista sonora maestra con el flujo de video compuesto por GPU/CPU, sin alterar ni remezclar pistas individuales.

## Consecuencias
- Paridad PCM verificable automáticamente mediante pruebas de regresión (`test_rt_vs_offline_pcm_parity`).
- Garantía arquitectónica de que lo que suena en la sesión es exactamente lo que sale en el WAV y en el MP4 final.
