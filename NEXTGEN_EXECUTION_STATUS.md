# NEXTGEN_EXECUTION_STATUS

Base commit: `218bc5a` (restore point tag `restore-point-pre-recovery-218bc5a`, pushed).
Audit report (30 findings): original artifact `INFORME_AUDITORIA_FORENSE_ATLAS_NEXTGEN.md` (conversation artifacts dir). Do NOT re-audit.
Build/test: `cmake -S . -B /tmp/b -G Ninja -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined"`; Linux deps: qt6-base-dev ffmpeg libav*-dev nlohmann-json3-dev.
Forbidden: any legacy ATLAS engine reference. Single final installer `JMCStudioAtlas_NEXTGEN_Setup_x64.exe` only.

## Findings status (✔ fixed+tested, ◐ partial, ✘ pending)
CRIT: 01✘ 02✘ 03✔ 04✘ 05◐ 06✔ 07◐ 08✔(in-process libav MP4, tail preserved, test PASS; Windows HW encoders unverified) 09✘ 10✔
HIGH: 01✘ 02✘ 03✔ 04✔ 05✔(WAV16/24/32,FLAC,MP3,resample; UI import button pending) 06✘ 07✘ 08✔(streaming WAV + realtime bounce flag) 09✘ 10✘
MED: 01✔ 02✔ 03✘ 04✘ 05✘ 06◐   LOW: 01✘ 02✘ 03✘ 04✘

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
