#pragma once

#include "atlas/core/types.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace atlas::core {

struct WavFileData {
    uint32_t sampleRate{0};
    uint16_t channels{0};
    /// Planar float samples: samples[channel][frame]
    std::vector<std::vector<float>> samples;
};

/// Non-RT WAV reader supporting IEEE 32-bit float WAV files written by WavWriter / MultitrackRecorder.
bool readWavFloat(const std::string& path, WavFileData& outData);

/// Imports WAV (PCM 8/16/24/32, float, extensible), FLAC and MP3 into planar float.
/// If `targetSampleRate` > 0 and differs from the file rate, resamples with a windowed-sinc filter.
bool readAudioFile(const std::string& path, WavFileData& outData, uint32_t targetSampleRate = 0);

/// Resamples planar audio with a windowed-sinc interpolator (band-limited when downsampling).
void resamplePlanar(WavFileData& data, uint32_t targetRate);

/// Imports any supported audio file as a timeline clip at `timelineStart` (stems / backing tracks).
bool importAudioFileAsClip(const std::string& path, SamplePos timelineStart, uint32_t targetSampleRate,
                           graph::AudioClip& outClip);

/// Streaming WAV reader (any PCM/float format) delivering interleaved float in chunks (O(chunk) RAM).
class WavStreamReader {
public:
    WavStreamReader();
    ~WavStreamReader();
    WavStreamReader(const WavStreamReader&) = delete;
    WavStreamReader& operator=(const WavStreamReader&) = delete;
    bool open(const std::string& path);
    [[nodiscard]] uint32_t sampleRate() const noexcept;
    [[nodiscard]] uint32_t channels() const noexcept;
    [[nodiscard]] uint64_t totalFrames() const noexcept;
    /// Reads up to `frames` interleaved frames; returns frames actually read (0 at EOF).
    size_t read(float* interleaved, size_t frames);
private:
    struct Impl;
    Impl* impl_;
};

/// Loads a recorded take WAV into a non-destructive AudioClip, applying recording latency compensation
/// by trimming `latencyCompSamples` from the start of the recorded audio so overdubs align sample-accurately.
bool loadRecordedTakeAsClip(const std::string& wavPath,
                            SamplePos timelineStartPos,
                            uint32_t latencyCompSamples,
                            graph::AudioClip& outClip);

} // namespace atlas::core
