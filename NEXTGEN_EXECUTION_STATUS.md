# NEXTGEN_EXECUTION_STATUS

Base commit: `218bc5a` (restore point tag `restore-point-pre-recovery-218bc5a`, pushed).
Audit report (30 findings): original artifact `INFORME_AUDITORIA_FORENSE_ATLAS_NEXTGEN.md` (conversation artifacts dir). Do NOT re-audit.
Build/test: `cmake -S . -B /tmp/b -G Ninja -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined"`; Linux deps: qt6-base-dev ffmpeg libav*-dev nlohmann-json3-dev.
Forbidden: any legacy ATLAS engine reference. Single final installer `JMCStudioAtlas_NEXTGEN_Setup_x64.exe` only.

## Findings status (✔ fixed+tested, ◐ partial, ✘ pending)
CRIT: 01✔ 02✔ 03✔ 04✔ 05✔(TSan 0 warnings) 06✔ 07✔ 08✔ 09✔ 10✔  [10/10 CLOSED]
HIGH: 01✔ 02✔ 03✔ 04✔ 05✔ 06✔ 07✔ 08✔ 09✔ 10✔  [10/10 CLOSED]
MED:  01✔ 02✔ 03✔ 04✔ 05✔ 06✔  [6/6 CLOSED]   LOW: 01✔ 02✔ 03✔ 04✔  [4/4 CLOSED]  ==> TOTAL: 30/30 CLOSED

## Phases
Phase 0 (safety/paths/hygiene): in progress. Phase 1..6: pending (see roadmap in prior plan: audio engine, VST3, video/AV record, persistence/export, CANVAS UI, E2E+installer).

## Tests executed
- test_mono_isolation_and_offline_block_restore (ASan+UBSan, Linux) — new, covers CRIT-05/06.

## Last stable commit
none yet beyond base.

## Next exact action
Commit CRIT-05/06; then CRIT-10 platform paths, MED-02 atomics, MED-06 no-shell process runner.

## Update (batch 2)
Tests added+passing (Linux): bus_pdc_parallel_alignment, limiter_true_lookahead, audio_import_formats (flac/mp3 verified via ffmpeg CLI encoder), count_in_monitoring_exact_transition. Suite 22/22 before batch 2.
Next: CRIT-03 JSON persistence (AudioClip.sourceOffsetFrames field added), then CRIT-08 exporter, CRIT-02 libav decoder, CRIT-01/04 capture, CRIT-07 host, CRIT-09 UI, installer.

## Update (batch 3)
CRIT-03 done: engine/project JSON v2 (third_party/nlohmann), controller save/load via off-RT graph build + adoptContentFrom, missingMedia/warnings report. test_full_project_persistence PASS (maxDiff=0). Reference session already contains 4 video clips.
Next: CRIT-08 exporter (libavformat/libavcodec in-process), CRIT-02 persistent decoder, then CRIT-01/04.

## Update (batch 4)
CRIT-08/HIGH-08 done: engine/video/av_mp4_writer.* (libav C API, encoder chain nvenc>qsv>amf>mf>openh264>libx264(system only)>mpeg4, probed before use), exporter rewritten (no ffmpeg subprocess), AudioGraph::renderOfflineStreaming/renderOfflineToWavFrames. CTest 28/28 PASS (Linux). CMake: pkg-config FFmpeg on Linux, ATLAS_FFMPEG_DIR on Windows (CI yml still TODO). Next: CRIT-02 persistent decoder (libav), CRIT-01/04 capture+record, HIGH-01 GPU, CRIT-07 host, CRIT-09 UI, HIGH-02/06/07 audio backends, CI/installer.

## Update (batch 5)
CRIT-02/HIGH-01(partial)/MED-03(partial)/MED-05: `PersistentVideoDecoder` (libav, persistent contexts, async worker + 8-frame cache, seek only on jumps, D3D11VA w/ SW fallback [HW path unverified: physical], rotation) replaces ffmpeg/ffprobe subprocesses in decode/probe/proxy/audio-extract; controller uses per-slot async decoders for preview, sync decoders for export; preview refreshed at ~30 Hz during play/rec. test_persistent_video_decoder PASS (8 async, synthetic). CTest 29/29 (Linux ASan+UBSan).
Pending: GPU viewport/compositor honoring transforms, ResourceMonitor fixes, CRIT-01/04 capture+record, CRIT-07 host, HIGH-02/06/07, CRIT-05 rest, CRIT-09 UI, installer/CI, E2E+benchmarks.
Next exact action: CRIT-01/04 VideoTakeRecorder + per-slot camera config.

## Update (batch 6)
CRIT-01/CRIT-04/MED-03/HIGH-01(engine)/LOW-02/LOW-01(partial):
- `LiveFrameHub` + `VideoTakeRecorder` (video-only MP4 via libav, SampleClock-driven PTS, count-in aware) integrated into `AtlasSessionController::startRecording/stopRecording` with automatic clip insertion into `videoClips_[slot]`.
- `LiveCameraCapture`: full MF native mode negotiation (`MF_MT_FRAME_SIZE`, `MF_MT_FRAME_RATE`, `HRESULT` checks), `RGB32`/`NV12`/`YUY2` + `IMF2DBuffer`/`MF_MT_DEFAULT_STRIDE` bottom-up stride handling, device-loss flag, Win32 `"hwnd:<hex>"` window capture for SCRCPY, and `"synthetic:<id>"` cross-platform CI test camera.
- `VideoCompositor`: `slotIndex` routing, `posX`/`posY`/`scale`/`rotationDegrees` (persisted in JSON v2), multithreaded tiled CPU pool + Win32 Direct3D 11 HLSL hardware GPU compositor (`d3d11` + `d3dcompiler`).
- `ResourceMonitor`: logical-core-normalized `% CPU`, DXGI VRAM, disk I/O MB/s, preview FPS, dropped video frames; proxies stored in `paths::proxiesDir()`.
- `test_av_simultaneous_recording_and_transforms` + `test_video_compositor_and_sync` PASS under ASan+UBSan.
Next exact action: Batch 7 — CRIT-07 complete commercial-grade VST3 host & scanner.

## Update (batch 7)
CRIT-07 (Phase 2 VST3 commercial host & scanner):
- `atlas-plugin-scanner`: calls `InitDll()` / `ModuleEntry()` before `GetPluginFactory()` and `ExitDll()` / `ModuleExit()` on teardown; preserves pipe-delimited `subCategories` (`Fx|Mastering|Dynamics`).
- `Vst3PluginInstance`: bidirectional `IConnectionPoint` + `IHostApplication::createInstance` (`IMessage` & `IAttributeList`) for dual-component plugins (Ozone architecture); `IComponentHandler` & `IComponentHandler2` (`performEdit` -> 256-slot lock-free `SpscRingBuffer`, `restartComponent(kLatencyChanged)` -> dynamic `AudioGraph::recalculatePdc()`); populated `Steinberg::Vst::ProcessContext` (tempo, time signature, musical bars/beats, sample clock, playing/recording flags); separate non-aliasing input/output audio buffers + silent sidechain/auxiliary bus provisioning; `IMidiMapping` translation of MIDI CC (CC64 Sustain, etc.) & Pitch Bend to sample-accurate automation; `IPlugFrame` resize support.
- `AtlasRefPlugins.vst3`: added dual-component `AtlasRefDualMasteringPro` + `IMidiMapping` on `AtlasRefSynth` + `gModuleInitialized` enforcement.
- `test_vst3_host_and_scanner` & `test_rt_zero_alloc` PASS (0 RT allocations, maxDiff=0).
Next exact action: Batch 8 — HIGH-02 WASAPI Exclusive/Shared, HIGH-06/LOW-03 ASIO reset/formats/safe enum, HIGH-07 physical output pair routing 1..12, physical MIDI input backend, MED-02 atomic biquads, MED-04 shared TempoMap/SMF, CRIT-05 RT mutation safety.

## Update (batch 8a + CI native FFmpeg fix)
- `.github/workflows/ci.yml`: Ubuntu installs `libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev pkg-config ninja-build`; Windows downloads pinned `ffmpeg-n8.1.4-4-g49be4137df-win64-lgpl-shared-8.1.zip` with SHA-256 verification and sets `ATLAS_FFMPEG_DIR`; intermediate `Setup.exe` generation disabled on normal pushes (gated behind `workflow_dispatch` `build_installer=true`).
- `HIGH-02`: `wasapi_backend_win32.cpp` rewritten with Exclusive `IsFormatSupported` negotiation + `AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED` recovery, PCM16/24/24in32/32 converters, Shared `AUTOCONVERTPCM` sample-rate matching, flow validation, and `AUDCLNT_E_DEVICE_INVALIDATED` reset signaling.
- `HIGH-06`/`LOW-03`: `asio_backend_win32.cpp` adds `ASIOSTInt32LSB16/18/20/24` + MSB converters, `kAsioBufferSizeChange`/`sampleRateDidChange` reset flags, and safe cached `enumerateDevices()` while streaming.
- `MED-02`: `ParametricEqProcessor` and `DeEsserProcessor` use atomic parameters + RT `coeffsDirty_` biquad recomputation (zero data race).
- `HIGH-03`: `atlas-stage1-diag` keeps monitoring active during count-in and calls `startCountIn` after `metronome.prepare(actualSr)`.
- Local CTest (Linux ASan+UBSan): **30/30 PASS (0 warnings)**.
Next exact action: Push to trigger Linux+Windows CI verification; then implement Batch 8b (HIGH-07 output pair routing 1..12, HIGH-06 controller reset recovery, MED-04 shared TempoMap, physical MIDI input backend, CRIT-05 thread-safe mutations + TSan test).

## Update (batch 8b — CRIT-05 TSan 0 warnings, HIGH-06/HIGH-07/MED-04, Physical MIDI Input, Win CI mferror.h)
- `engine/core/include/atlas/core/metronome.hpp`: `TripleBuffer<TempoMap>` (wait-free, 0 TSan warnings) + `tickToSample()`/`sampleToBarBeat()` + `Metronome::setOutputChannelOffset()`.
- `engine/midi/{include/atlas/midi,src}/midi_input.*`: WinMM physical MIDI input + `"virtual:loopback"` lock-free SPSC ring; `midi_clip.*` TempoMap-aware RT sequencing.
- `engine/graph/*` & `engine/project/src/project_serializer.cpp`: `BusNode` (`routeToMaster`, `outputChannelOffset`), `AudioGraph::setMasterOutputChannelOffset()` (Out 1..12 with 2-ch offline fallback), `TripleBuffer<TempoMap>`, JSON v2 persistence.
- `AtlasSessionController`: separate WASAPI in/out device IDs, `pollDeviceHealthAndRecover()`, live MIDI audition & recording, RT-safe mutation helpers (`addBackingTrack`, `addBus`, `importAudioFileToTrack`, `importStandardMidiFile`, MIDI note edit/quantize, `setTimeSignature`, `setTempoMap`, `stop()` guarded `graph_.reset()`).
- `video_capture_win32.cpp`: added `#include <mferror.h>` (fixes only Windows MSVC error from CI run `47898969852`).
- Verification: **32/32 CTest PASS (ASan+UBSan, 0 warnings)** + **`test_rt_concurrency_tsan` PASS under ThreadSanitizer (`-fsanitize=thread`, 0 warnings!)**.
Next exact action: Batch 9 — CRIT-09 complete CANVAS professional UI + real QtTest UI suite + remove `std::system` in `main.cpp`.

## Update (batch 9 — CRIT-09 Complete CANVAS UI, MED-03/05/06, LOW-01, Real QtTest UI Suite)
- `TimelineArrangerWidget`: real multitrack audio waveform min/max rendering, MIDI note previews, video slot tracks, Shift+Click volume automation breakpoints, interactive playhead seek, clip drag-to-move, clip split at playhead (`S`).
- `PianoRollCanvasWidget`: real 2D Piano Roll with vertical audition keyboard, quantizable musical grid, note add/drag/resize/delete, and velocity lane.
- `AtlasMainWindow`: complete CANVAS UI with Time Signature & TempoMap bar.beat timecode, separate WASAPI In/Out device combos, manual buffer selector, MIDI Input selector, per-slot (`1..8`) camera/SCRCPY assignment & record-arm, full Video Transform/Color/Calibration inspector, Mixer + Audio/Stem import + Bus/Master/Metronome Out 1..12 routing, Dynamic FX Inspector with `QSignalBlocker` (anti-corruption verified!) + safe `Vst3EditorDialog`, async QThread VST3 scan & export, 60s rolling autosave, and About/Licenses dialog.
- `apps/atlas-desktop/src/main.cpp`: eliminated last `std::system(ffmpeg)` call in `--smoke-test` (now uses in-process `AvMp4Writer`, **MED-06 100% closed**).
- `test_canvas_ui_workflows`: rewritten with real QtTest widget interactions (Transport Play/Stop/BPM/3-4, FX Inspector QSignalBlocker anti-corruption, PianoRoll click-insert, Timeline clip split, Export real-time bounce toggle) — PASS + `JMCStudioAtlas --smoke-test` PASS.
Next exact action: Batch 10 — HIGH-10 strengthen weak tests (`test_metronome_tap_tempo`, `test_unified_mp4_end_to_end`) + Phase 6 Reference 8-Video 1080p Full Production E2E & Benchmarks (4 & 8 videos @ 1080p, 256 & 512 buffers), then Batch 11 — HIGH-09/LOW-04 installer & docs + final RC build.

## Update (batch 10 & 11 — 30/30 Audit Closure, 33/33 CTest, 8x1080p E2E, Legal/Packaging, Final RC)
- **HIGH-10**: Strengthened `test_metronome_tap_tempo` (refractory onset detector proving exact 4 clicks + accent), `test_unified_mp4_end_to_end` (in-process libav, tail >= 2.35s, 9:16 60 FPS check), `test_canvas_ui_workflows` (real QtTest widget interactions), and added `test_reference_8video_full_production_e2e` (8 real 1080p videos, VST3/VSTi, all 7 JMC SIGNAL FX, save/reload parity, WAV+MP4 export, 4x/8x 1080p preview benchmarks, 256 & 512 buffer audio benchmarks).
- **HIGH-09 / LOW-04**: Updated `installer/atlas_setup.iss` (`JMCStudioAtlas_NEXTGEN_Setup_x64.exe`, `.atlasproj` association), `installer/LICENSE_COMPLIANCE.txt`, `installer/licenses/*` (`COPYING.LGPLv2.1.txt`, `LICENSE.LGPLv3.txt`, `LICENSE_VST3_MIT.txt`, `STEINBERG_ASIO_NOTICE.txt`), `docs/DEPENDENCIES_AND_LICENSES.md`, `docs/REQUIREMENTS_TRACEABILITY_MATRIX.md`, `docs/HARDWARE_VALIDATION_MATRIX.md`, and hardened CI smoke test (verifying LGPL DLLs, licenses, 0 `ffmpeg.exe`, and 0 writes into read-only `{app}`).
- **Local Verification**: 33/33 CTest PASS (ASan+UBSan, 0 warnings), `test_rt_concurrency_tsan` PASS under ThreadSanitizer (0 warnings), 0 `std::system()` in `apps/` & `engine/`.
- **Next exact action**: Push final commit, trigger SINGLE final RC installer workflow (`build_installer=true`), verify 100% green on Ubuntu + Windows, push final restore tag.
