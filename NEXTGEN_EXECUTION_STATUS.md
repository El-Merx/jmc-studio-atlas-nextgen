# NEXTGEN_EXECUTION_STATUS

Base commit: `218bc5a` (restore point tag `restore-point-pre-recovery-218bc5a`, pushed).
Audit report (30 findings): original artifact `INFORME_AUDITORIA_FORENSE_ATLAS_NEXTGEN.md` (conversation artifacts dir). Do NOT re-audit.
Build/test: `cmake -S . -B /tmp/b -G Ninja -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined"`; Linux deps: qt6-base-dev ffmpeg libav*-dev nlohmann-json3-dev.
Forbidden: any legacy ATLAS engine reference. Single final installer `JMCStudioAtlas_NEXTGEN_Setup_x64.exe` only.

## Findings status (✔ fixed+tested, ◐ partial, ✘ pending)
CRIT: 01✘ 02✘ 03✘ 04✘ 05◐ 06✔ 07◐(scanner: TSV escape, no-shell runner w/ 8s timeout, no inner-DLL rescan; host features pending) 08✘ 09✘ 10✔(paths; UI error msg)
HIGH: 01✘ 02✘ 03✔ 04✔ 05✔(WAV16/24/32,FLAC,MP3,resample; UI import button pending) 06✘ 07✘ 08✘ 09✘ 10✘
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
