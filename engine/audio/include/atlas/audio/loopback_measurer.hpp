#pragma once

#include "atlas/core/types.hpp"
#include "atlas/dsp/audio_buffer.hpp"

#include <atomic>
#include <cstdint>

namespace atlas::audio {

struct LoopbackMeasurementResult {
    bool detected{false};
    uint32_t measuredRoundTripSamples{0};
    double measuredRoundTripMs{0.0};
    float detectedPeakAmplitude{0.0f};
};

/// Real-time safe impulse-based round-trip loopback latency measurer.
/// Sends a single Dirac impulse (+0.9f) on output channel 0 and measures the exact
/// sample offset when the impulse returns on input channel 0.
class LoopbackLatencyMeasurer {
public:
    void arm(SampleRate sampleRate, float detectionThreshold = 0.25f, uint32_t maxSearchSamples = 48000) noexcept;

    /// Called inside the RT audio callback. Strictly zero-alloc and lock-free.
    void processRT(const dsp::AudioBuffer& inputs, dsp::AudioBuffer& outputs, BufferSize numFrames) noexcept;

    [[nodiscard]] bool isFinished() const noexcept { return finished_.load(std::memory_order_acquire); }
    [[nodiscard]] LoopbackMeasurementResult result() const noexcept;

private:
    SampleRate sampleRate_{48000.0};
    float threshold_{0.25f};
    uint32_t maxSearchSamples_{48000};

    std::atomic<bool> armed_{false};
    std::atomic<bool> finished_{false};
    bool impulseSent_{false};
    uint32_t elapsedSamples_{0};

    std::atomic<bool> detected_{false};
    std::atomic<uint32_t> measuredSamples_{0};
    std::atomic<float> peakAmplitude_{0.0f};
};

} // namespace atlas::audio
