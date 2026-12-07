#pragma once

#include "atlas/core/types.hpp"
#include "atlas/dsp/audio_buffer.hpp"
#include "atlas/dsp/delay_line.hpp"

#include <atomic>
#include <cmath>
#include <string_view>

#include "atlas/midi/midi_event.hpp"
#include <vector>

namespace atlas::dsp {

/// Musical & sample transport context delivered per audio block to tempo-aware processors and VST3 plugins.
struct TransportContext {
    double sampleRate{48000.0};
    SamplePos projectTimeSamples{0};
    double projectTimeQuarterNotes{0.0};
    double barPositionQuarterNotes{0.0};
    double tempoBpm{120.0};
    int32_t timeSigNumerator{4};
    int32_t timeSigDenominator{4};
    bool isPlaying{false};
    bool isRecording{false};
};

/// Base interface for all native DSP effects, virtual instruments, and VST3 wrappers.
class IAudioProcessor {
public:
    virtual ~IAudioProcessor() = default;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    virtual void prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) = 0;
    virtual void reset() noexcept = 0;
    [[nodiscard]] virtual uint32_t getLatencySamples() const noexcept { return 0; }
    /// Returns true once if the processor dynamically changed its reported latency (e.g. VST3 kLatencyChanged).
    [[nodiscard]] virtual bool consumeLatencyChanged() noexcept { return false; }

    [[nodiscard]] virtual bool acceptsMidi() const noexcept { return false; }
    [[nodiscard]] virtual bool isInstrument() const noexcept { return false; }
    virtual void setProcessingMode(bool /*offline*/) noexcept {}
    virtual void setTransportContext(const TransportContext& /*ctx*/) noexcept {}

    void setBypassed(bool bypassed) noexcept { bypassed_.store(bypassed, std::memory_order_release); }
    [[nodiscard]] bool isBypassed() const noexcept { return bypassed_.load(std::memory_order_acquire); }

    /// Parameter automation interface (normalized 0.0 .. 1.0)
    [[nodiscard]] virtual uint32_t getParameterCount() const noexcept { return 0; }
    virtual bool setParameterNormalized(uint32_t /*paramId*/, double /*value*/) noexcept { return false; }
    [[nodiscard]] virtual double getParameterNormalized(uint32_t /*paramId*/) const noexcept { return 0.0; }

    /// Preset & session state persistence (non-RT thread)
    [[nodiscard]] virtual std::vector<uint8_t> saveState() const { return {}; }
    virtual bool loadState(const std::vector<uint8_t>& /*state*/) { return false; }

    /// RT-safe processing method. Must never allocate or block.
    virtual void process(AudioBuffer& buffer, BufferSize numFrames) noexcept = 0;

    /// RT-safe processing with sample-accurate MIDI events (used by instruments & MIDI FX).
    virtual void processWithMidi(AudioBuffer& buffer,
                                 const midi::MidiBuffer& /*midiIn*/,
                                 BufferSize numFrames) noexcept {
        process(buffer, numFrames);
    }

protected:
    std::atomic<bool> bypassed_{false};
};

/// Simple RT-safe Gain + Constant-Power Pan processor.
class GainPanProcessor final : public IAudioProcessor {
public:
    [[nodiscard]] std::string_view name() const noexcept override { return "GainPan"; }

    void prepare(SampleRate /*sampleRate*/, BufferSize /*maxBlockSize*/, ChannelCount /*channels*/) override {}
    void reset() noexcept override {}

    void setGainLinear(float gain) noexcept { gain_.store(gain, std::memory_order_release); }
    void setPan(float pan) noexcept {
        if (pan < -1.0f) pan = -1.0f;
        if (pan > 1.0f) pan = 1.0f;
        pan_.store(pan, std::memory_order_release);
    }

    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept override {
        if (isBypassed()) {
            return;
        }
        const float g = gain_.load(std::memory_order_acquire);
        const float p = pan_.load(std::memory_order_acquire);

        if (buffer.channels() >= 2) {
            constexpr float kPiOver4 = 0.7853981633974483f;
            const float angle = (p + 1.0f) * kPiOver4;
            const float gainL = g * std::cos(angle) * 1.41421356f;
            const float gainR = g * std::sin(angle) * 1.41421356f;
            float* l = buffer.channelData(0);
            float* r = buffer.channelData(1);
            for (BufferSize i = 0; i < numFrames; ++i) {
                l[i] *= gainL;
                r[i] *= gainR;
            }
        } else if (buffer.channels() == 1) {
            float* m = buffer.channelData(0);
            for (BufferSize i = 0; i < numFrames; ++i) {
                m[i] *= g;
            }
        }
    }

private:
    std::atomic<float> gain_{1.0f};
    std::atomic<float> pan_{0.0f};
};

/// Deterministic stateful one-pole low-pass filter (verifies stateful DSP parity RT vs Offline).
class OnePoleLowPassProcessor final : public IAudioProcessor {
public:
    explicit OnePoleLowPassProcessor(float cutoffHz = 2000.0f) : cutoffHz_(cutoffHz) {}

    [[nodiscard]] std::string_view name() const noexcept override { return "OnePoleLowPass"; }

    void prepare(SampleRate sampleRate, BufferSize /*maxBlockSize*/, ChannelCount channels) override {
        sampleRate_ = sampleRate;
        channels_ = channels;
        z1_.assign(channels, 0.0f);
        updateCoeff();
    }

    void reset() noexcept override {
        for (float& s : z1_) {
            s = 0.0f;
        }
    }

    void setCutoffHz(float hz) noexcept {
        cutoffHz_ = hz;
        updateCoeff();
    }

    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept override {
        if (isBypassed()) {
            return;
        }
        const float a = coeff_;
        const ChannelCount ch = std::min(channels_, buffer.channels());
        for (ChannelCount c = 0; c < ch; ++c) {
            float* data = buffer.channelData(c);
            float state = z1_[c];
            for (BufferSize i = 0; i < numFrames; ++i) {
                state += a * (data[i] - state);
                data[i] = state;
            }
            z1_[c] = state;
        }
    }

private:
    void updateCoeff() noexcept {
        constexpr double kTwoPi = 6.28318530717958647692;
        const double x = std::exp(-kTwoPi * static_cast<double>(cutoffHz_) / sampleRate_);
        coeff_ = static_cast<float>(1.0 - x);
    }

    SampleRate sampleRate_{48000.0};
    ChannelCount channels_{2};
    float cutoffHz_{2000.0f};
    float coeff_{0.2f};
    std::vector<float> z1_;
};

/// Deterministic fixed-latency processor (models lookahead limiters / linear-phase EQ for PDC tests).
class FixedLatencyProcessor final : public IAudioProcessor {
public:
    explicit FixedLatencyProcessor(uint32_t latencySamples) : latencySamples_(latencySamples) {}

    [[nodiscard]] std::string_view name() const noexcept override { return "FixedLatencyProcessor"; }

    void prepare(SampleRate /*sampleRate*/, BufferSize /*maxBlockSize*/, ChannelCount channels) override {
        delay_.prepare(channels, latencySamples_);
        delay_.setDelaySamples(latencySamples_);
    }

    void reset() noexcept override { delay_.reset(); }

    [[nodiscard]] uint32_t getLatencySamples() const noexcept override {
        return isBypassed() ? 0 : latencySamples_;
    }

    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept override {
        if (isBypassed()) {
            return;
        }
        delay_.process(buffer, numFrames);
    }

private:
    uint32_t latencySamples_{0};
    DelayLine delay_;
};

} // namespace atlas::dsp
