cmake_minimum_required(VERSION 3.20)
project(JMCStudioAtlasNextGen VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ATLAS_BUILD_DESKTOP "Build JMCStudioAtlas Qt 6 CANVAS desktop application if Qt6 is found" ON)
option(ATLAS_BUILD_TESTS "Build automated unit, stability, and architecture verification tests" ON)
set(ATLAS_ASIO_SDK_DIR "" CACHE PATH "Optional path to Steinberg ASIO SDK root directory (Windows)")

if (ATLAS_BUILD_DESKTOP)
    find_package(Qt6 COMPONENTS Widgets QUIET)
endif()

# Use static CRT (/MT) only when building standalone CLI tools without Qt6 DLLs
if (MSVC AND NOT Qt6_FOUND)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

function(atlas_apply_warnings target_name)
    if (MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Fetch Official Steinberg VST3 pluginterfaces (v3.8.1_build_84 — MIT License)
# ---------------------------------------------------------------------------
include(FetchContent)
FetchContent_Declare(
    vst3_pluginterfaces
    GIT_REPOSITORY https://github.com/steinbergmedia/vst3_pluginterfaces.git
    GIT_TAG v3.8.1_build_84
    GIT_SHALLOW TRUE
    SOURCE_DIR "${CMAKE_BINARY_DIR}/vst3_inc/pluginterfaces"
)
FetchContent_MakeAvailable(vst3_pluginterfaces)

add_library(atlas_vst3_pluginterfaces STATIC
    ${vst3_pluginterfaces_SOURCE_DIR}/base/coreiids.cpp
    ${vst3_pluginterfaces_SOURCE_DIR}/base/funknown.cpp
    ${vst3_pluginterfaces_SOURCE_DIR}/base/ustring.cpp
    ${vst3_pluginterfaces_SOURCE_DIR}/base/conststringtable.cpp
)
target_include_directories(atlas_vst3_pluginterfaces PUBLIC "${CMAKE_BINARY_DIR}/vst3_inc")

# ---------------------------------------------------------------------------
# 1. atlas_core (Clock, Metronome, Lock-Free SPSC, Telemetry, Recorders, ResourceMonitor)
# ---------------------------------------------------------------------------
add_library(atlas_core STATIC
    engine/core/src/wav_writer.cpp
    engine/core/src/wav_reader.cpp
    engine/core/src/disk_recorder.cpp
    engine/core/src/multitrack_recorder.cpp
    engine/core/src/resource_monitor.cpp
)
target_include_directories(atlas_core PUBLIC
    engine/core/include
    engine/dsp/include
    engine/midi/include
    engine/graph/include
)
find_package(Threads REQUIRED)
target_link_libraries(atlas_core PUBLIC Threads::Threads)
if (WIN32)
    target_link_libraries(atlas_core PRIVATE psapi)
endif()
atlas_apply_warnings(atlas_core)

# ---------------------------------------------------------------------------
# 2. atlas_midi (Sample-Accurate MidiBuffer, MidiClip, Piano Roll Quantize, SMF I/O, Built-in VSTi)
# ---------------------------------------------------------------------------
add_library(atlas_midi STATIC
    engine/midi/src/midi_clip.cpp
    engine/midi/src/smf_io.cpp
)
target_include_directories(atlas_midi PUBLIC engine/midi/include)
target_link_libraries(atlas_midi PUBLIC atlas_core)
atlas_apply_warnings(atlas_midi)

# ---------------------------------------------------------------------------
# 3. atlas_dsp (AudioBuffer, PDC DelayLine, IAudioProcessor, 7 JMC SIGNAL FX)
# ---------------------------------------------------------------------------
add_library(atlas_dsp STATIC
    engine/dsp/src/jmc_signal_fx.cpp
)
target_include_directories(atlas_dsp PUBLIC engine/dsp/include)
target_link_libraries(atlas_dsp PUBLIC atlas_core atlas_midi)
atlas_apply_warnings(atlas_dsp)

# ---------------------------------------------------------------------------
# 4. atlas_vst3 (Steinberg VST3 SDK 3.8+ MIT Host & Out-of-Process Plugin Registry)
# ---------------------------------------------------------------------------
add_library(atlas_vst3 STATIC
    engine/vst3/src/vst3_iids.cpp
    engine/vst3/src/plugin_registry.cpp
    engine/vst3/src/vst3_host.cpp
)
target_include_directories(atlas_vst3 PUBLIC engine/vst3/include)
target_link_libraries(atlas_vst3 PUBLIC atlas_core atlas_dsp atlas_midi atlas_vst3_pluginterfaces)
if (UNIX AND NOT APPLE)
    target_link_libraries(atlas_vst3 PRIVATE ${CMAKE_DL_LIBS})
endif()
atlas_apply_warnings(atlas_vst3)

# ---------------------------------------------------------------------------
# 5. atlas_graph (Unified Audio Processing Graph: RT + Offline Master Export)
# ---------------------------------------------------------------------------
add_library(atlas_graph STATIC
    engine/graph/src/audio_graph.cpp
)
target_include_directories(atlas_graph PUBLIC engine/graph/include)
target_link_libraries(atlas_graph PUBLIC atlas_core atlas_dsp atlas_midi)
atlas_apply_warnings(atlas_graph)

# ---------------------------------------------------------------------------
# 6. atlas_project (Crash-Safe Atomic Project Persistence & Recovery)
# ---------------------------------------------------------------------------
add_library(atlas_project STATIC
    engine/project/src/project_serializer.cpp
)
target_include_directories(atlas_project PUBLIC engine/project/include)
target_link_libraries(atlas_project PUBLIC atlas_graph atlas_dsp atlas_midi atlas_core)
atlas_apply_warnings(atlas_project)

# ---------------------------------------------------------------------------
# 6b. atlas_video (1-8 Video Compositor, A/V Sync, DXGI/MF Capture, Unified Exporter)
# ---------------------------------------------------------------------------
add_library(atlas_video STATIC
    engine/video/src/video_compositor.cpp
    engine/video/src/video_capture_win32.cpp
    engine/video/src/unified_exporter.cpp
)
target_include_directories(atlas_video PUBLIC engine/video/include)
target_link_libraries(atlas_video PUBLIC atlas_graph atlas_core atlas_dsp)
if (WIN32)
    target_link_libraries(atlas_video PRIVATE dxgi mf mfplat mfreadwrite mfuuid ole32)
endif()
atlas_apply_warnings(atlas_video)

# ---------------------------------------------------------------------------
# 7. atlas_audio (IAudioBackend, LoopbackSim, LoopbackMeasurer, WASAPI, ASIO)
# ---------------------------------------------------------------------------
add_library(atlas_audio STATIC
    engine/audio/src/loopback_sim_backend.cpp
    engine/audio/src/loopback_measurer.cpp
    engine/audio/src/wasapi_backend_win32.cpp
    engine/audio/src/asio_backend_win32.cpp
)
target_include_directories(atlas_audio PUBLIC engine/audio/include)
target_link_libraries(atlas_audio PUBLIC atlas_core atlas_dsp)
if (WIN32)
    target_link_libraries(atlas_audio PRIVATE ole32 avrt mmdevapi advapi32 user32)
    if (ATLAS_ASIO_SDK_DIR AND EXISTS "${ATLAS_ASIO_SDK_DIR}/common/asio.h")
        target_compile_definitions(atlas_audio PRIVATE ATLAS_ENABLE_ASIO=1)
        target_include_directories(atlas_audio PRIVATE
            "${ATLAS_ASIO_SDK_DIR}/common"
            "${ATLAS_ASIO_SDK_DIR}/host"
            "${ATLAS_ASIO_SDK_DIR}/host/pc"
        )
    endif()
endif()
atlas_apply_warnings(atlas_audio)

# ---------------------------------------------------------------------------
# 8. Executables: Stage 1 Diagnostic CLI & Out-of-Process VST3 Scanner
# ---------------------------------------------------------------------------
add_executable(atlas_stage1_probe
    apps/atlas-stage1-cli/main.cpp
)
target_link_libraries(atlas_stage1_probe PRIVATE atlas_audio atlas_graph atlas_core atlas_dsp atlas_midi)
atlas_apply_warnings(atlas_stage1_probe)

add_executable(atlas_stage1_diag
    apps/atlas-stage1-diag/main.cpp
)
target_link_libraries(atlas_stage1_diag PRIVATE atlas_audio atlas_graph atlas_core atlas_dsp atlas_midi)
atlas_apply_warnings(atlas_stage1_diag)

add_executable(atlas_plugin_scanner
    apps/atlas-plugin-scanner/main.cpp
)
target_link_libraries(atlas_plugin_scanner PRIVATE atlas_vst3)
atlas_apply_warnings(atlas_plugin_scanner)

if (Qt6_FOUND)
    add_executable(JMCStudioAtlas
        apps/atlas-desktop/src/main.cpp
        apps/atlas-desktop/src/AtlasSessionController.cpp
        apps/atlas-desktop/src/AtlasMainWindow.cpp
        apps/atlas-desktop/src/AtlasMainWindow.hpp
    )
    set_target_properties(JMCStudioAtlas PROPERTIES
        AUTOMOC ON
        WIN32_EXECUTABLE ON
    )
    target_link_libraries(JMCStudioAtlas PRIVATE
        Qt6::Widgets
        atlas_video
        atlas_project
        atlas_audio
        atlas_graph
        atlas_vst3
        atlas_midi
        atlas_core
        atlas_dsp
    )
    atlas_apply_warnings(JMCStudioAtlas)
endif()

# ---------------------------------------------------------------------------
# 9. Cumulative Automated Tests (Stages 0 + 1 + 2 + 3 + 4)
# ---------------------------------------------------------------------------
if (ATLAS_BUILD_TESTS)
    enable_testing()

    set(ATLAS_TEST_TARGETS
        test_spsc_ring_buffer
        test_rt_zero_alloc
        test_pdc_alignment
        test_rt_vs_offline_pcm_parity
        test_loopback_latency
        test_metronome_tap_tempo
        test_multitrack_overdub_compensation
        test_sustained_stress_stability
        test_channel_isolation_and_wav_parity
        test_device_recovery_and_reopen
        test_midi_smf_roundtrip
        test_midi_vsti_and_offline_parity
        test_vst3_host_and_scanner
        test_jmc_signal_fx_chain
        test_mixer_buses_sends_automation_export
        test_project_save_load_recovery
        test_video_compositor_and_sync
        test_unified_audio_video_export
    )

    foreach(t ${ATLAS_TEST_TARGETS})
        add_executable(${t} tests/${t}.cpp)
        target_link_libraries(${t} PRIVATE atlas_video atlas_project atlas_audio atlas_graph atlas_vst3 atlas_midi atlas_core atlas_dsp)
        atlas_apply_warnings(${t})
        add_test(NAME ${t} COMMAND ${t})
    endforeach()
endif()
