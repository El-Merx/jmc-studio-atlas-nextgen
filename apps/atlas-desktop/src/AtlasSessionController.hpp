#pragma once
#include "atlas/core/platform_paths.hpp"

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
#include "atlas/core/wav_reader.hpp"
#include "atlas/core/spsc_ring_buffer.hpp"
#include "atlas/midi/builtin_instruments.hpp"
#include "atlas/midi/midi_input.hpp"
#include "atlas/midi/smf_io.hpp"
#include "atlas/project/project_serializer.hpp"
#include "atlas/video/unified_exporter.hpp"
#include "atlas/video/video_capture_and_gpu.hpp"
#include "atlas/video/video_compositor.hpp"
#include "atlas/video/video_file_decoder.hpp"
#include "atlas/video/persistent_video_decoder.hpp"
#include "atlas/video/video_take_recorder.hpp"
#include "atlas/vst3/plugin_registry.hpp"
#include "atlas/vst3/vst3_host.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace atlas::ui {

struct RecordedVideoTakeInfo {
    uint32_t slotIndex{0};
    std::string mp4Path;
    double timelineStartSec{0.0};
    double durationSec{0.0};
    double fps{30.0};
    uint64_t framesWritten{0};
    std::string encoder;
};

struct RecordedMidiEvent {
    SamplePos samplePos{0};
    midi::MidiEvent ev{};
};

/// Real-time engine coordinator backing the CANVAS Qt 6 desktop UI.
/// Every UI control invokes real engine methods here — zero synthetic preview/export frames
/// and zero hardcoded 2x2 channel limits.
class AtlasSessionController {
public:
    AtlasSessionController();
    ~AtlasSessionController();

    // Device & Engine Lifecycle (full multichannel I/O + separate WASAPI in/out + reset recovery)
    [[nodiscard]] std::vector<audio::AudioDeviceInfo> listAudioDevices(const std::string& backendKey);
    bool openAudioEngine(const std::string& backendKey,
                         const std::string& deviceId,
                         SampleRate sr,
                         BufferSize bufferSize,
                         ChannelCount requestedInputs = 0,
                         ChannelCount requestedOutputs = 0,
                         const std::string& outputDeviceId = "");
    void closeAudioEngine();
    bool openAsioControlPanel();
    /// Polls backend reset requests (ASIO kAsioResetRequest / WASAPI AUDCLNT_E_DEVICE_INVALIDATED)
    /// and lost live cameras; automatically reopens audio with the requested buffer size if needed.
    bool pollDeviceHealthAndRecover(std::string* outStatus = nullptr);

    // Physical & Virtual MIDI Input
    [[nodiscard]] std::vector<midi::MidiInputDeviceInfo> listMidiInputDevices() const;
    bool openMidiInput(const std::string& deviceId);
    void closeMidiInput();
    [[nodiscard]] midi::MidiInputDevice& midiInput() noexcept { return midiInput_; }

    [[nodiscard]] ChannelCount activeInputChannels() const noexcept { return activeInputChannels_; }
    [[nodiscard]] ChannelCount activeOutputChannels() const noexcept { return activeOutputChannels_; }

    // Multichannel Track, Bus & Clip Management (RT-safe via ScopedMutation)
    size_t addAudioTrack(const std::string& name, ChannelCount physicalInputStart = 0, uint16_t recordChannels = 1);
    size_t addMidiTrack(const std::string& name);
    size_t addBackingTrack(const std::string& name);
    size_t addBus(const std::string& name, bool routeToMaster = true, ChannelCount outputChannelOffset = 0);
    bool setTrackInput(size_t trackIdx, ChannelCount physicalInputStart, uint16_t recordChannels);
    bool importAudioFileToTrack(size_t trackIdx,
                                const std::string& filePath,
                                SamplePos timelineStart = 0,
                                std::string* outError = nullptr);
    bool importStandardMidiFile(size_t trackIdx,
                                const std::string& midiPath,
                                bool applyTempoMap = true);
    bool addMidiNote(size_t trackIdx, int64_t startTick, int64_t durationTicks,
                     uint8_t pitch, uint8_t velocity = 100, uint8_t channel = 0);
    bool removeMidiNote(size_t trackIdx, size_t noteIdx);
    bool moveMidiNote(size_t trackIdx, size_t noteIdx, int64_t newStartTick, uint8_t newPitch);
    bool resizeMidiNote(size_t trackIdx, size_t noteIdx, int64_t newDurationTicks);
    bool quantizeTrackMidi(size_t trackIdx, int64_t gridTicks, double strength = 1.0);

    // Real VST3 Effect & VSTi Instrument Management (RT-safe via ScopedMutation)
    bool insertVst3Effect(size_t trackIdx,
                          const std::string& bundlePath,
                          const std::string& classUidHex = "",
                          std::string* outError = nullptr);
    bool removeTrackInsert(size_t trackIdx, size_t insertIdx);
    bool moveTrackInsert(size_t trackIdx, size_t fromIdx, size_t toIdx);
    bool loadVst3Instrument(size_t trackIdx,
                            const std::string& bundlePath,
                            const std::string& classUidHex = "",
                            std::string* outError = nullptr);
    bool openVst3Editor(size_t trackIdx, size_t insertIdx, void* nativeParentHandle);
    bool openVst3InstrumentEditor(size_t trackIdx, void* nativeParentHandle);

    // Transport & Non-Destructive Multitrack Audio + MIDI + Video Recording
    void setRecordingDirectory(std::string dir);
    [[nodiscard]] const std::string& lastError() const noexcept { return lastError_; }
    [[nodiscard]] const std::string& recordingDirectory() const noexcept { return recordingDir_; }
    void play();
    void stop();
    bool startRecording(uint32_t countInBars);
    /// Stops audio, MIDI & video recording, flushes WAVs/MP4s, and automatically inserts takes into timeline.
    std::vector<core::RecordedTakeInfo> stopRecording();
    [[nodiscard]] const std::vector<RecordedVideoTakeInfo>& lastRecordedVideoTakes() const noexcept {
        return lastRecordedVideoTakes_;
    }

    // Tempo, Time Signature & Metronome
    void setBpm(double bpm);
    void setTimeSignature(uint32_t numerator, uint32_t denominator);
    void setTempoMap(const core::TempoMap& tm);
    double tapTempo();
    void setMetronomeEnabled(bool enabled);
    void setMetronomeOutputChannelOffset(ChannelCount offset);

    // Session & Project Persistence
    void createReferenceSession();
    bool saveProject(const std::string& path);
    bool loadProject(const std::string& path);

    // Real Audiovisual Engine (real file import/decode, proxy generation, live camera capture + take recording)
    void setVideoSettings(video::AspectRatioMode aspect, video::LayoutTemplate tpl, video::PreviewQuality preview);
    bool importVideoClip(uint32_t slotIndex,
                         const std::string& videoFilePath,
                         bool generateProxy = true,
                         std::string* outError = nullptr);
    bool openLiveCamera(uint32_t slotIndex,
                        const std::string& deviceId,
                        uint32_t width = 1280,
                        uint32_t height = 720,
                        double fps = 30.0,
                        std::string* outError = nullptr);
    void closeLiveCamera(uint32_t slotIndex);
    void closeAllLiveCameras();
    [[nodiscard]] bool isLiveCameraOpen(uint32_t slotIndex) const noexcept;
    void setVideoSlotRecordArmed(uint32_t slotIndex, bool armed) noexcept;
    [[nodiscard]] bool isVideoSlotRecordArmed(uint32_t slotIndex) const noexcept;

    /// Renders a real preview frame from active live cameras and/or decoded real video files/proxies.
    video::VideoFrameRGBA renderVideoPreviewFrame();
    /// Drops all persistent preview decoders (call after media/project changes).
    void resetVideoDecoders();
    /// Exports unified master using real decoded full-resolution video frames + real AudioGraph.
    video::UnifiedExportResult exportUnifiedMaster(const video::UnifiedExportSettings& settings);

    // Accessors
    graph::AudioGraph& graph() noexcept { return graph_; }
    core::SampleClock& clock() noexcept { return clock_; }
    core::Metronome& metronome() noexcept { return metronome_; }
    core::RtTelemetry& telemetry() noexcept { return telemetry_; }
    core::ResourceMonitor& resourceMonitor() noexcept { return resourceMonitor_; }
    vst3::PluginRegistry& pluginRegistry() noexcept { return pluginRegistry_; }
    video::VideoCompositor& videoCompositor() noexcept { return videoCompositor_; }
    std::vector<video::VideoClipTrack>& videoClips() noexcept { return videoClips_; }
    project::ProjectMetadata& metadata() noexcept { return meta_; }

    [[nodiscard]] LatencyBreakdown currentLatency() const noexcept;
    [[nodiscard]] const project::ProjectMetadata& lastLoadReport() const noexcept { return lastLoadReport_; }
    [[nodiscard]] audio::IAudioBackend* audioBackend() noexcept { return backend_.get(); }
    [[nodiscard]] bool isAudioOpen() const noexcept { return backend_ != nullptr; }
    [[nodiscard]] bool isPlaying() const noexcept { return clock_.isRunning(); }
    [[nodiscard]] bool isRecording() const noexcept {
        return recorder_.isRecording() || anyVideoRecording_.load() || midiRecording_.load();
    }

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
    video::AspectRatioMode canvasAspect_{};
    video::LayoutTemplate canvasLayout_{};
    video::PreviewQuality canvasPreview_{};
    project::ProjectMetadata lastLoadReport_;

    midi::MidiInputDevice midiInput_;
    midi::MidiBuffer rtLiveMidi_;
    core::SpscRingBuffer<RecordedMidiEvent> midiRecordRing_{2048};
    std::atomic<bool> midiRecording_{false};
    SamplePos midiRecordStartSample_{0};
    std::vector<size_t> armedMidiTracks_;

    std::array<std::unique_ptr<video::LiveCameraCapture>, video::VideoCompositor::kMaxSimultaneousTakes> liveCameras_;
    std::array<std::unique_ptr<video::LiveFrameHub>, video::VideoCompositor::kMaxSimultaneousTakes> liveCameraHubs_;
    std::array<std::unique_ptr<video::VideoTakeRecorder>, video::VideoCompositor::kMaxSimultaneousTakes> videoRecorders_;
    std::array<bool, video::VideoCompositor::kMaxSimultaneousTakes> videoSlotArmed_{};
    std::array<std::string, video::VideoCompositor::kMaxSimultaneousTakes> activeVideoTakePaths_;
    std::array<double, video::VideoCompositor::kMaxSimultaneousTakes> activeVideoTakeFps_{};
    SamplePos videoRecordStartSample_{0};
    std::chrono::steady_clock::time_point videoRecordWallStart_{};
    std::atomic<bool> anyVideoRecording_{false};
    std::vector<RecordedVideoTakeInfo> lastRecordedVideoTakes_;

    std::array<video::VideoFrameRGBA, video::VideoCompositor::kMaxSimultaneousTakes> decodedSlotFrames_;
    std::array<std::unique_ptr<video::PersistentVideoDecoder>, video::VideoCompositor::kMaxSimultaneousTakes> slotDecoders_;
    std::array<std::string, video::VideoCompositor::kMaxSimultaneousTakes> slotDecoderPath_;

    std::string recordingDir_{atlas::core::paths::recordingsDir().string()};
    std::string lastError_;
    uint32_t takeCounter_{0};
    ChannelCount activeInputChannels_{0};
    dsp::AudioBuffer rtInScratch_;   // count-in transition split (preallocated, RT-safe)
    dsp::AudioBuffer rtOutScratch_;
    ChannelCount activeOutputChannels_{0};

    // Last opened audio config for automatic reset recovery (HIGH-06)
    std::string activeBackendKey_;
    std::string activeDeviceId_;
    std::string activeOutputDeviceId_;
    SampleRate activeRequestedSr_{48000.0};
    BufferSize activeRequestedBuf_{256};
    ChannelCount activeRequestedIn_{0};
    ChannelCount activeRequestedOut_{0};

    std::unique_ptr<audio::IAudioBackend> backend_;
    std::atomic<uint64_t> activeBudgetUs_{5333};
    std::atomic<bool> audioActive_{false};
};

} // namespace atlas::ui
