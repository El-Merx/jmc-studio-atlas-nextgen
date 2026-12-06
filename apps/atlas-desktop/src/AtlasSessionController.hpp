#pragma once

#include "atlas/audio/asio_backend.hpp"
#include "atlas/audio/loopback_sim_backend.hpp"
#include "atlas/audio/wasapi_backend.hpp"
#include "atlas/core/metronome.hpp"
#include "atlas/core/multitrack_recorder.hpp"
#include "atlas/core/resource_monitor.hpp"
#include "atlas/core/rt_telemetry.hpp"
#include "atlas/core/sample_clock.hpp"
#include "atlas/dsp/jmc_signal_fx.hpp"
#include "atlas/graph/audio_graph.hpp"
#include "atlas/midi/builtin_instruments.hpp"
#include "atlas/midi/smf_io.hpp"
#include "atlas/project/project_serializer.hpp"
#include "atlas/video/unified_exporter.hpp"
#include "atlas/video/video_capture_and_gpu.hpp"
#include "atlas/video/video_compositor.hpp"
#include "atlas/vst3/plugin_registry.hpp"
#include "atlas/vst3/vst3_host.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace atlas::ui {

/// Real-time engine coordinator backing the CANVAS Qt 6 desktop UI.
/// Every UI control invokes real engine methods here — zero simulated or disconnected controls.
class AtlasSessionController {
public:
    AtlasSessionController();
    ~AtlasSessionController();

    // Device & Engine Lifecycle
    [[nodiscard]] std::vector<audio::AudioDeviceInfo> listAudioDevices(const std::string& backendKey);
    bool openAudioEngine(const std::string& backendKey,
                         const std::string& deviceId,
                         SampleRate sr,
                         BufferSize bufferSize);
    void closeAudioEngine();
    bool openAsioControlPanel();

    // Transport
    void play();
    void stop();
    bool startRecording(uint32_t countInBars);
    void stopRecording();

    // Tempo & Metronome
    void setBpm(double bpm);
    double tapTempo();
    void setMetronomeEnabled(bool enabled);

    // Session & Reference Project
    void createReferenceSession();
    bool saveProject(const std::string& path);
    bool loadProject(const std::string& path);

    // Video & Export
    void setVideoSettings(video::AspectRatioMode aspect, video::LayoutTemplate tpl, video::PreviewQuality preview);
    video::VideoFrameRGBA renderVideoPreviewFrame();
    video::UnifiedExportResult exportUnifiedMaster(const video::UnifiedExportSettings& settings);

    // Accessors
    graph::AudioGraph& graph() noexcept { return graph_; }
    core::SampleClock& clock() noexcept { return clock_; }
    core::RtTelemetry& telemetry() noexcept { return telemetry_; }
    core::ResourceMonitor& resourceMonitor() noexcept { return resourceMonitor_; }
    vst3::PluginRegistry& pluginRegistry() noexcept { return pluginRegistry_; }
    video::VideoCompositor& videoCompositor() noexcept { return videoCompositor_; }
    std::vector<video::VideoClipTrack>& videoClips() noexcept { return videoClips_; }
    project::ProjectMetadata& metadata() noexcept { return meta_; }

    [[nodiscard]] LatencyBreakdown currentLatency() const noexcept;
    [[nodiscard]] bool isAudioOpen() const noexcept { return backend_ != nullptr; }
    [[nodiscard]] bool isPlaying() const noexcept { return clock_.isRunning(); }
    [[nodiscard]] bool isRecording() const noexcept { return recorder_.isRecording(); }

private:
    project::ProjectMetadata meta_;
    graph::AudioGraph graph_;
    core::SampleClock clock_;
    core::Metronome metronome_;
    core::TapTempo tapTempo_;
    core::MultitrackRecorder recorder_{48000 * 8};
    core::RtTelemetry telemetry_;
    core::ResourceMonitor resourceMonitor_;
    vst3::PluginRegistry pluginRegistry_;
    video::VideoCompositor videoCompositor_;
    std::vector<video::VideoClipTrack> videoClips_;
    std::vector<video::VideoFrameRGBA> previewSourceFrames_;

    std::unique_ptr<audio::IAudioBackend> backend_;
    std::atomic<uint64_t> activeBudgetUs_{5333};
    std::atomic<bool> audioActive_{false};
};

} // namespace atlas::ui
