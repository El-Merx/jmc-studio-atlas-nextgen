#pragma once

#include "atlas/core/rt_telemetry.hpp"
#include "atlas/core/types.hpp"
#include "atlas/dsp/audio_buffer.hpp"
#include "atlas/dsp/delay_line.hpp"
#include "atlas/dsp/processor.hpp"
#include "atlas/graph/automation.hpp"
#include "atlas/midi/midi_clip.hpp"
#include "atlas/midi/midi_event.hpp"

#include <atomic>
#include <functional>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace atlas::graph {

enum class ProcessingQualityMode : uint32_t {
    HighQualityMix = 0,
    LowLatencyTracking = 1
};

struct BypassedPluginNotice {
    size_t trackIndex{0};
    std::string trackName;
    std::string pluginName;
    uint32_t reportedLatencySamples{0};
    uint32_t thresholdSamples{0};
};

struct AudioClip {
    SamplePos timelineStart{0};
    ChannelCount channels{2};
    std::string sourceFilePath;
    /// Frames trimmed from the start of the source file (e.g. overdub latency compensation). Persisted so
    /// reload reproduces the exact same alignment (CRIT-03).
    SamplePos sourceOffsetFrames{0};
    /// Planar audio data: samples[channel][frame]
    std::vector<std::vector<float>> samples;

    [[nodiscard]] SamplePos lengthFrames() const noexcept {
        return samples.empty() ? 0 : static_cast<SamplePos>(samples[0].size());
    }
};

/// Copyable relaxed-atomic scalar so UI/control threads can write mixer controls while the RT
/// callback reads them without a data race (audit MED-02). Copy happens only in non-RT structural edits.
template <typename T>
struct RtParam {
    std::atomic<T> v;
    RtParam(T x = T{}) noexcept : v(x) {}
    RtParam(const RtParam& o) noexcept : v(o.v.load(std::memory_order_relaxed)) {}
    RtParam& operator=(const RtParam& o) noexcept { v.store(o.v.load(std::memory_order_relaxed), std::memory_order_relaxed); return *this; }
    RtParam& operator=(T x) noexcept { v.store(x, std::memory_order_relaxed); return *this; }
    operator T() const noexcept { return v.load(std::memory_order_relaxed); }
    [[nodiscard]] T load() const noexcept { return v.load(std::memory_order_relaxed); }
};

struct SendRoute {
    size_t targetBusIndex{0};
    float sendGainLinear{0.5f};
    bool preFader{false};
};

struct BusNode {
    std::string name;
    RtParam<bool> mute{false};
    RtParam<bool> solo{false};
    RtParam<float> gainLinear{1.0f};
    RtParam<float> pan{0.0f};
    /// HIGH-07: true = sum into Master mix; false = independent Cue/Monitor bus routed directly
    /// to physical output pair [outputChannelOffset, outputChannelOffset + 1] (e.g. Out 3-4 .. 11-12).
    RtParam<bool> routeToMaster{true};
    RtParam<ChannelCount> outputChannelOffset{0};
    float lastGL_{-1.0f}, lastGR_{-1.0f}; // RT-only smoothing state
    std::vector<std::shared_ptr<dsp::IAudioProcessor>> inserts;

    dsp::AudioBuffer scratchBuffer;
    uint32_t reportedInsertLatency{0};
    dsp::DelayLine pdcDelayLine;   // aligns this bus with the highest-latency bus (HIGH-04)
    uint32_t appliedPdcDelay{0};
};

struct TrackNode {
    std::string name;
    RtParam<bool> mute{false};
    RtParam<bool> solo{false};
    RtParam<bool> recordArmed{false};
    /// Disabling inputMonitoring only disables live hardware pass-through;
    /// it NEVER silences or modifies recorded clips or their insert chain.
    RtParam<bool> inputMonitoring{false};
    /// Section 6: Backing/accompaniment tracks do not occupy audiovisual canvas slots.
    bool isBackingTrack{false};
    ChannelCount inputChannelOffset{0};
    uint16_t recordChannels{1}; // 1 = mono, 2 = stereo
    RtParam<float> gainLinear{1.0f};
    RtParam<float> pan{0.0f};
    float lastGL_{-1.0f}, lastGR_{-1.0f}; // RT-only smoothing state

    AutomationLane volumeAutomation;
    AutomationLane panAutomation;

    std::vector<AudioClip> clips;
    std::vector<midi::MidiClip> midiClips;
    std::shared_ptr<dsp::IAudioProcessor> instrument;
    std::vector<std::shared_ptr<dsp::IAudioProcessor>> inserts;
    std::vector<SendRoute> sends;

    // Preallocated RT working state (never resized during processBlock)
    dsp::AudioBuffer scratchBuffer;
    midi::MidiBuffer scratchMidi;
    dsp::DelayLine pdcDelayLine;
    uint32_t reportedInsertLatency{0};
    uint32_t appliedPdcDelay{0};
};

/// Unified Audio Processing Graph.
/// Shared identically by Real-Time playback/monitoring AND Offline Master Export.
class AudioGraph {
public:
    static constexpr uint32_t kDefaultMaxPdcSamples = 32768;

    /// Non-RT RAII guard for structural mutations (add/remove track, insert VST3, load take, offline render).
    /// RT callback checks atomic counter wait-free and never blocks; UI thread waits for any in-flight block to exit.
    struct ScopedMutation {
        std::atomic<uint32_t>& depth;
        std::atomic<bool>& rtActive;
        ScopedMutation(std::atomic<uint32_t>& d, std::atomic<bool>& rt) noexcept : depth(d), rtActive(rt) {
            depth.fetch_add(1, std::memory_order_acq_rel);
            while (rtActive.load(std::memory_order_acquire)) {
                // Spin-yield on non-RT UI thread until in-flight RT callback exits (typically <200 us)
            }
        }
        ~ScopedMutation() { depth.fetch_sub(1, std::memory_order_acq_rel); }
    };

    [[nodiscard]] ScopedMutation beginStructuralMutation() noexcept {
        return ScopedMutation(mutationDepth_, rtInProcessBlock_);
    }

    void clear() {
        auto guard = beginStructuralMutation();
        tracks_.clear();
        buses_.clear();
        masterInserts_.clear();
        masterVolumeAutomation_.clear();
        masterGain_.store(1.0f, std::memory_order_release);
        totalLatencySamples_ = 0;
    }

    /// When true (count-in), recorded clips and MIDI sequences are silent; live input monitoring stays active.
    void setMonitorOnly(bool on) noexcept { monitorOnly_.store(on, std::memory_order_release); }

    /// Replaces ALL content with `other`'s (project load). `other` was built off the RT thread, so the
    /// RT callback is only stalled for the pointer swap + prepare, not for plugin DLL loading.
    void adoptContentFrom(AudioGraph& other) {
        auto guard = beginStructuralMutation();
        tracks_ = std::move(other.tracks_);
        buses_ = std::move(other.buses_);
        masterInserts_ = std::move(other.masterInserts_);
        masterVolumeAutomation_ = std::move(other.masterVolumeAutomation_);
        masterGain_.store(other.masterGain_.load(std::memory_order_acquire), std::memory_order_release);
        bpm_.store(other.bpm_.load(std::memory_order_acquire), std::memory_order_release);
        totalLatencySamples_ = 0;
        if (sampleRate_ > 0.0 && maxBlockSize_ > 0) prepare(sampleRate_, maxBlockSize_, maxPdcSamples_);
    }

    size_t addTrack(std::string name);
    TrackNode& track(size_t index) { return tracks_.at(index); }
    [[nodiscard]] const TrackNode& track(size_t index) const { return tracks_.at(index); }
    [[nodiscard]] size_t trackCount() const noexcept { return tracks_.size(); }

    size_t addBus(std::string name);
    BusNode& bus(size_t index) { return buses_.at(index); }
    [[nodiscard]] const BusNode& bus(size_t index) const { return buses_.at(index); }
    [[nodiscard]] size_t busCount() const noexcept { return buses_.size(); }

    /// Attaches all 7 default JMC SIGNAL FX (initially bypassed) to `trackIndex`.
    void attachDefaultSignalFx(size_t trackIndex, bool initiallyBypassed = true);
    /// Reorders an insert effect inside a track's FX chain.
    bool moveTrackInsert(size_t trackIndex, size_t fromIdx, size_t toIdx);
    /// Removes an insert effect from a track's FX chain.
    bool removeTrackInsert(size_t trackIndex, size_t insertIdx);

    void addMasterInsert(std::shared_ptr<dsp::IAudioProcessor> proc);
    void setMasterGainLinear(float gain) noexcept { masterGain_.store(gain, std::memory_order_release); }
    [[nodiscard]] const std::vector<std::shared_ptr<dsp::IAudioProcessor>>& masterInserts() const noexcept { return masterInserts_; }
    [[nodiscard]] float masterGainLinear() const noexcept { return masterGain_.load(std::memory_order_acquire); }
    void setMasterOutputChannelOffset(ChannelCount offset) noexcept {
        masterOutputChannelOffset_.store(offset, std::memory_order_release);
    }
    [[nodiscard]] ChannelCount masterOutputChannelOffset() const noexcept {
        return masterOutputChannelOffset_.load(std::memory_order_acquire);
    }
    AutomationLane& masterVolumeAutomation() noexcept { return masterVolumeAutomation_; }
    [[nodiscard]] const AutomationLane& masterVolumeAutomation() const noexcept { return masterVolumeAutomation_; }

    void setBpm(double bpm) noexcept {
        const double b = bpm > 10.0 ? bpm : 120.0;
        bpm_.store(b, std::memory_order_release);
        core::TempoMap tm = tempoMap();
        if (tm.size() <= 1) {
            tm.setInitial(b, timeSigNumerator(), timeSigDenominator());
            setTempoMap(tm);
        }
    }
    [[nodiscard]] double bpm() const noexcept { return bpm_.load(std::memory_order_acquire); }
    void setTimeSignature(uint8_t num, uint8_t den) noexcept {
        const uint8_t n = num > 0 ? num : 4;
        const uint8_t d = den > 0 ? den : 4;
        timeSigNum_.store(n, std::memory_order_release);
        timeSigDen_.store(d, std::memory_order_release);
        core::TempoMap tm = tempoMap();
        if (tm.size() <= 1) {
            tm.setInitial(bpm(), n, d);
            setTempoMap(tm);
        }
    }
    [[nodiscard]] uint8_t timeSigNumerator() const noexcept { return timeSigNum_.load(std::memory_order_acquire); }
    [[nodiscard]] uint8_t timeSigDenominator() const noexcept { return timeSigDen_.load(std::memory_order_acquire); }
    void setTempoMap(const core::TempoMap& map) noexcept {
        tempoMapBuf_.publish(map);
        if (map.size() > 0) {
            bpm_.store(map[0].bpm, std::memory_order_release);
            timeSigNum_.store(static_cast<uint8_t>(map[0].numerator), std::memory_order_release);
            timeSigDen_.store(static_cast<uint8_t>(map[0].denominator), std::memory_order_release);
        }
    }
    [[nodiscard]] const core::TempoMap& tempoMap() const noexcept {
        return tempoMapBuf_.uiLatest();
    }
    void setTransportActive(bool playing, bool recording = false) noexcept {
        transportPlaying_.store(playing, std::memory_order_release);
        transportRecording_.store(recording, std::memory_order_release);
    }

    /// Section 4: Low-Latency Tracking mode vs High-Quality Mix mode.
    void setQualityMode(ProcessingQualityMode mode, uint32_t lowLatencyThresholdSamples = 144) noexcept;
    [[nodiscard]] ProcessingQualityMode qualityMode() const noexcept {
        return static_cast<ProcessingQualityMode>(qualityMode_.load(std::memory_order_acquire));
    }
    [[nodiscard]] std::vector<BypassedPluginNotice> lowLatencyBypassedPlugins() const;

    /// Must be called on non-RT thread before streaming or offline export.
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, uint32_t maxPdcSamples = kDefaultMaxPdcSamples);

    /// Recalculates per-track PDC compensation so all parallel tracks align sample-accurately at Master.
    void recalculatePdc() noexcept;

    /// Resets all DSP states, instruments, buses, and delay lines for deterministic playback/export from t=0.
    void reset() noexcept;

    [[nodiscard]] uint32_t totalGraphLatencySamples() const noexcept { return totalLatencySamples_; }
    [[nodiscard]] SampleRate sampleRate() const noexcept { return sampleRate_; }

    /// STRICTLY RT-SAFE: zero heap allocations, zero locks, zero I/O.
    void processBlock(SamplePos timelinePos,
                      const dsp::AudioBuffer* liveInputs,
                      dsp::AudioBuffer& masterOut,
                      BufferSize numFrames,
                      core::RtTelemetry* telemetry = nullptr,
                      const midi::MidiBuffer* liveMidiInput = nullptr) noexcept;

    /// Offline master render using the EXACT same processBlock() path in HighQualityMix mode.
    /// Supports full/range export + optional effect tail extension (`maxTailFrames`).
    dsp::AudioBuffer renderOfflineToBuffer(SamplePos startPos,
                                           SamplePos totalFrames,
                                           BufferSize blockSize = 256,
                                           SamplePos maxTailFrames = 0);

    using OfflineSink = std::function<bool(const float* left, const float* right, BufferSize frames)>;

    /// Core offline renderer: block-by-block through the EXACT RT processBlock path; `sink` receives each
    /// rendered block (return false to abort). `realTimeBounce` paces at 1x wall-clock and keeps plugins
    /// in live mode (for RT-only VST3 plugins). Returns frames rendered (including the effect tail).
    SamplePos renderOfflineStreaming(SamplePos startPos, SamplePos totalFrames, BufferSize blockSize,
                                     SamplePos maxTailFrames, bool realTimeBounce, const OfflineSink& sink);

    /// Offline master render streamed to a 32-bit float WAV file (O(1) RAM).
    /// Returns the number of frames written (>= 0) or -1 on failure.
    SamplePos renderOfflineToWavFrames(const std::string& wavPath,
                                       SamplePos startPos,
                                       SamplePos totalFrames,
                                       BufferSize blockSize = 256,
                                       SamplePos maxTailFrames = 0,
                                       bool realTimeBounce = false);

    /// Convenience wrapper: true on success.
    bool renderOfflineToWav(const std::string& wavPath,
                            SamplePos startPos,
                            SamplePos totalFrames,
                            BufferSize blockSize = 256,
                            SamplePos maxTailFrames = 0);

private:
    void processBlockInternal(SamplePos timelinePos,
                              const dsp::AudioBuffer* liveInputs,
                              dsp::AudioBuffer& masterOut,
                              BufferSize numFrames,
                              core::RtTelemetry* telemetry,
                              const midi::MidiBuffer* liveMidiInput) noexcept;

    [[nodiscard]] bool isTemporarilyBypassedForTracking(const dsp::IAudioProcessor& proc) const noexcept;

    SampleRate sampleRate_{48000.0};
    BufferSize maxBlockSize_{256};
    uint32_t maxPdcSamples_{kDefaultMaxPdcSamples};
    uint32_t totalLatencySamples_{0};
    dsp::AudioBuffer directMix_;      // Track->Master direct path, delayed to match the slowest bus
    dsp::DelayLine directDelay_;
    dsp::AudioBuffer masterMix_;      // Stereo master bus mix prior to physical output pair routing
    uint32_t directPdcDelay_{0};

    std::vector<TrackNode> tracks_;
    std::vector<BusNode> buses_;
    std::vector<std::shared_ptr<dsp::IAudioProcessor>> masterInserts_;
    AutomationLane masterVolumeAutomation_;
    std::atomic<float> masterGain_{1.0f};
    std::atomic<ChannelCount> masterOutputChannelOffset_{0};
    std::atomic<double> bpm_{120.0};
    std::atomic<uint8_t> timeSigNum_{4};
    std::atomic<uint8_t> timeSigDen_{4};
    core::TripleBuffer<core::TempoMap> tempoMapBuf_{};
    std::atomic<bool> transportPlaying_{true};
    std::atomic<bool> transportRecording_{false};
    std::atomic<uint32_t> qualityMode_{static_cast<uint32_t>(ProcessingQualityMode::HighQualityMix)};
    std::atomic<uint32_t> lowLatencyThreshold_{144}; // 3.0 ms @ 48 kHz
    std::atomic<uint32_t> mutationDepth_{0};
    std::atomic<bool> rtInProcessBlock_{false};
    std::atomic<bool> monitorOnly_{false};
};

} // namespace atlas::graph
