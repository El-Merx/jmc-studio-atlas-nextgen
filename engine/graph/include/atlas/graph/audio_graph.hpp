#pragma once

#include "atlas/core/rt_telemetry.hpp"
#include "atlas/core/types.hpp"
#include "atlas/dsp/audio_buffer.hpp"
#include "atlas/dsp/delay_line.hpp"
#include "atlas/dsp/processor.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace atlas::graph {

struct AudioClip {
    SamplePos timelineStart{0};
    ChannelCount channels{2};
    /// Planar audio data: samples[channel][frame]
    std::vector<std::vector<float>> samples;

    [[nodiscard]] SamplePos lengthFrames() const noexcept {
        return samples.empty() ? 0 : static_cast<SamplePos>(samples[0].size());
    }
};

struct TrackNode {
    std::string name;
    bool mute{false};
    bool solo{false};
    bool recordArmed{false};
    /// Disabling inputMonitoring only disables live hardware pass-through;
    /// it NEVER silences or modifies recorded clips or their insert chain.
    bool inputMonitoring{false};
    ChannelCount inputChannelOffset{0};
    float gainLinear{1.0f};
    float pan{0.0f};

    std::vector<AudioClip> clips;
    std::vector<std::shared_ptr<dsp::IAudioProcessor>> inserts;

    // Preallocated RT working state (never resized during processBlock)
    dsp::AudioBuffer scratchBuffer;
    dsp::DelayLine pdcDelayLine;
    uint32_t reportedInsertLatency{0};
    uint32_t appliedPdcDelay{0};
};

/// Unified Audio Processing Graph.
/// Shared identically by Real-Time playback/monitoring AND Offline Master Export.
class AudioGraph {
public:
    static constexpr uint32_t kDefaultMaxPdcSamples = 32768;

    size_t addTrack(std::string name);
    TrackNode& track(size_t index) { return tracks_.at(index); }
    [[nodiscard]] const TrackNode& track(size_t index) const { return tracks_.at(index); }
    [[nodiscard]] size_t trackCount() const noexcept { return tracks_.size(); }

    void addMasterInsert(std::shared_ptr<dsp::IAudioProcessor> proc);
    void setMasterGainLinear(float gain) noexcept { masterGain_.store(gain, std::memory_order_release); }

    /// Must be called on non-RT thread before streaming or offline export.
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, uint32_t maxPdcSamples = kDefaultMaxPdcSamples);

    /// Recalculates per-track PDC compensation so all parallel tracks align sample-accurately at Master.
    void recalculatePdc() noexcept;

    /// Resets all DSP states and delay lines for deterministic playback/export from t=0.
    void reset() noexcept;

    [[nodiscard]] uint32_t totalGraphLatencySamples() const noexcept { return totalLatencySamples_; }
    [[nodiscard]] SampleRate sampleRate() const noexcept { return sampleRate_; }

    /// STRICTLY RT-SAFE: zero heap allocations, zero locks, zero I/O.
    void processBlock(SamplePos timelinePos,
                      const dsp::AudioBuffer* liveInputs,
                      dsp::AudioBuffer& masterOut,
                      BufferSize numFrames,
                      core::RtTelemetry* telemetry = nullptr) noexcept;

    /// Offline master render using the EXACT same processBlock() path.
    /// Renders `totalFrames` starting at `startPos` into a planar stereo AudioBuffer.
    dsp::AudioBuffer renderOfflineToBuffer(SamplePos startPos,
                                           SamplePos totalFrames,
                                           BufferSize blockSize = 256);

    /// Offline master render directly to a 32-bit float WAV file.
    bool renderOfflineToWav(const std::string& wavPath,
                            SamplePos startPos,
                            SamplePos totalFrames,
                            BufferSize blockSize = 256);

private:
    SampleRate sampleRate_{48000.0};
    BufferSize maxBlockSize_{256};
    uint32_t maxPdcSamples_{kDefaultMaxPdcSamples};
    uint32_t totalLatencySamples_{0};

    std::vector<TrackNode> tracks_;
    std::vector<std::shared_ptr<dsp::IAudioProcessor>> masterInserts_;
    std::atomic<float> masterGain_{1.0f};
};

} // namespace atlas::graph
