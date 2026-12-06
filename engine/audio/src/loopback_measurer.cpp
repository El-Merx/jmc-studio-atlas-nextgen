#include "atlas/audio/loopback_measurer.hpp"

#include <cmath>

namespace atlas::audio {

void LoopbackLatencyMeasurer::arm(SampleRate sampleRate,
                                  float detectionThreshold,
                                  uint32_t maxSearchSamples) noexcept {
    sampleRate_ = sampleRate;
    threshold_ = detectionThreshold;
    maxSearchSamples_ = maxSearchSamples;
    impulseSent_ = false;
    elapsedSamples_ = 0;
    detected_.store(false, std::memory_order_release);
    measuredSamples_.store(0, std::memory_order_release);
    peakAmplitude_.store(0.0f, std::memory_order_release);
    finished_.store(false, std::memory_order_release);
    armed_.store(true, std::memory_order_release);
}

void LoopbackLatencyMeasurer::processRT(const dsp::AudioBuffer& inputs,
                                        dsp::AudioBuffer& outputs,
                                        BufferSize numFrames) noexcept {
    if (!armed_.load(std::memory_order_acquire) || finished_.load(std::memory_order_acquire)) {
        return;
    }

    outputs.clear(numFrames);

    // 1) Inspect input BEFORE emitting if impulse was already sent on an earlier block
    if (impulseSent_ && inputs.channels() > 0) {
        const float* in0 = inputs.channelData(0);
        for (BufferSize i = 0; i < numFrames; ++i) {
            const float a = std::fabs(in0[i]);
            if (a >= threshold_) {
                detected_.store(true, std::memory_order_release);
                measuredSamples_.store(elapsedSamples_ + i, std::memory_order_release);
                peakAmplitude_.store(a, std::memory_order_release);
                finished_.store(true, std::memory_order_release);
                armed_.store(false, std::memory_order_release);
                return;
            }
        }
        elapsedSamples_ += numFrames;
        if (elapsedSamples_ >= maxSearchSamples_) {
            finished_.store(true, std::memory_order_release);
            armed_.store(false, std::memory_order_release);
        }
        return;
    }

    // 2) First block: emit clean Dirac impulse at sample 0 of output channel 0
    if (!impulseSent_ && outputs.channels() > 0 && numFrames > 0) {
        outputs.channelData(0)[0] = 0.9f;
        impulseSent_ = true;
        elapsedSamples_ = numFrames; // Next callback starts at sample offset `numFrames`
    }
}

LoopbackMeasurementResult LoopbackLatencyMeasurer::result() const noexcept {
    LoopbackMeasurementResult r;
    r.detected = detected_.load(std::memory_order_acquire);
    r.measuredRoundTripSamples = measuredSamples_.load(std::memory_order_acquire);
    r.measuredRoundTripMs =
        sampleRate_ > 0.0 ? (static_cast<double>(r.measuredRoundTripSamples) * 1000.0) / sampleRate_ : 0.0;
    r.detectedPeakAmplitude = peakAmplitude_.load(std::memory_order_acquire);
    return r;
}

} // namespace atlas::audio
