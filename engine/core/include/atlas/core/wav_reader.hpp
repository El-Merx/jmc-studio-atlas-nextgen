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

/// Loads a recorded take WAV into a non-destructive AudioClip, applying recording latency compensation
/// by trimming `latencyCompSamples` from the start of the recorded audio so overdubs align sample-accurately.
bool loadRecordedTakeAsClip(const std::string& wavPath,
                            SamplePos timelineStartPos,
                            uint32_t latencyCompSamples,
                            graph::AudioClip& outClip);

} // namespace atlas::core
