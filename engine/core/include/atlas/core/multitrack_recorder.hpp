#pragma once

#include "atlas/core/spsc_ring_buffer.hpp"
#include "atlas/core/types.hpp"
#include "atlas/core/wav_writer.hpp"
#include "atlas/dsp/audio_buffer.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace atlas::core {

struct ArmedTrackSpec {
    size_t trackIndex{0};
    std::string wavPath;
    ChannelCount inputChannelStart{0};
    uint16_t channelCount{1}; // 1 = mono, 2 = stereo
};

struct RecordedTakeInfo {
    size_t trackIndex{0};
    std::string wavPath;
    uint16_t channelCount{1};
    SamplePos timelineStartPos{0};
    uint32_t latencyCompensationSamples{0};
    uint64_t framesWritten{0};
    uint64_t droppedSamples{0};
};

/// Lock-free non-destructive multitrack audio recorder.
/// Audio RT thread pushes planar input channels into per-track preallocated SPSC rings
/// (zero locks, zero heap allocations, zero disk I/O).
/// A single background disk worker drains all armed tracks to independent 32-bit float WAV files.
class MultitrackRecorder {
public:
    explicit MultitrackRecorder(size_t perTrackRingSamples = 48000 * 4 * 2);
    ~MultitrackRecorder();

    MultitrackRecorder(const MultitrackRecorder&) = delete;
    MultitrackRecorder& operator=(const MultitrackRecorder&) = delete;

    /// Arm and open WAV files for all specified tracks (non-RT thread).
    bool start(const std::vector<ArmedTrackSpec>& tracks,
               uint32_t sampleRate,
               SamplePos startTimelinePos,
               uint32_t latencyCompensationSamples = 0);

    /// Stop recording, flush all remaining audio in SPSC rings, close WAV files, and return take metadata.
    std::vector<RecordedTakeInfo> stop();

    /// RT-SAFE: called ONLY from the audio callback thread.
    /// Zero allocations, zero locks. Copies armed input channels into their respective SPSC rings.
    /// Returns total dropped samples across all tracks for this block (0 on healthy operation).
    size_t pushInputsRT(const dsp::AudioBuffer& liveInputs, BufferSize numFrames) noexcept;

    [[nodiscard]] bool isRecording() const noexcept {
        return running_.load(std::memory_order_acquire);
    }

    [[nodiscard]] uint64_t totalDroppedSamples() const noexcept;

private:
    struct TrackSlot {
        ArmedTrackSpec spec;
        SpscRingBuffer<float> ring;
        WavWriter writer;
        std::vector<float> rtInterleaveScratch; // preallocated in start(), never resized in RT
        std::atomic<uint64_t> droppedSamples{0};

        TrackSlot(const ArmedTrackSpec& s, size_t ringCap)
            : spec(s), ring(ringCap) {}
    };

    void workerLoop();

    size_t perTrackRingSamples_;
    std::vector<std::unique_ptr<TrackSlot>> slots_;
    SamplePos startTimelinePos_{0};
    uint32_t latencyCompSamples_{0};
    std::atomic<bool> running_{false};
    std::thread worker_;
};

} // namespace atlas::core
