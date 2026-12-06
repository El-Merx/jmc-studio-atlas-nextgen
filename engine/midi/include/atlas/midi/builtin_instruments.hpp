#pragma once

#include "atlas/dsp/processor.hpp"

#include <array>
#include <cmath>
#include <cstdint>

namespace atlas::midi {

/// Deterministic, zero-alloc 16-voice polyphonic virtual piano instrument.
/// Used for built-in Smart Session playback and end-to-end RT vs Offline PCM parity tests.
class AtlasPianoInstrument final : public dsp::IAudioProcessor {
public:
    static constexpr size_t kMaxVoices = 16;

    [[nodiscard]] std::string_view name() const noexcept override { return "ATLAS Piano (Built-in)"; }
    [[nodiscard]] bool acceptsMidi() const noexcept override { return true; }
    [[nodiscard]] bool isInstrument() const noexcept override { return true; }

    void prepare(SampleRate sampleRate, BufferSize /*maxBlockSize*/, ChannelCount /*channels*/) override {
        sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
        reset();
    }

    void reset() noexcept override {
        for (auto& v : voices_) {
            v = Voice{};
        }
    }

    void process(dsp::AudioBuffer& buffer, BufferSize numFrames) noexcept override {
        MidiBuffer empty;
        processWithMidi(buffer, empty, numFrames);
    }

    void processWithMidi(dsp::AudioBuffer& buffer,
                         const MidiBuffer& midiIn,
                         BufferSize numFrames) noexcept override {
        if (isBypassed() || numFrames == 0) {
            return;
        }

        constexpr double kTwoPi = 6.28318530717958647692;
        size_t evIdx = 0;
        const size_t evCount = midiIn.size();

        float* outL = buffer.channels() > 0 ? buffer.channelData(0) : nullptr;
        float* outR = buffer.channels() > 1 ? buffer.channelData(1) : outL;
        if (!outL) return;

        for (BufferSize i = 0; i < numFrames; ++i) {
            while (evIdx < evCount && midiIn[evIdx].sampleOffset <= i) {
                const auto& ev = midiIn[evIdx++];
                if (ev.isNoteOn()) {
                    triggerNote(ev.pitch(), ev.velocity());
                } else if (ev.isNoteOff()) {
                    releaseNote(ev.pitch());
                }
            }

            float mix = 0.0f;
            for (auto& v : voices_) {
                if (!v.active) continue;
                const double phaseInc = kTwoPi * v.freqHz / sampleRate_;
                // Warm harmonic piano-like timbre (fundamental + 2nd + 3rd harmonic)
                const float s = static_cast<float>(
                    0.70 * std::sin(v.phase) +
                    0.22 * std::sin(v.phase * 2.0) * v.env +
                    0.08 * std::sin(v.phase * 3.0) * v.env);
                mix += s * v.env * v.velocityGain;
                v.phase += phaseInc;
                if (v.phase > kTwoPi) v.phase -= kTwoPi;

                // Exponential decay + faster release
                v.env *= v.released ? v.releaseCoeff : v.decayCoeff;
                if (v.env < 1e-5f) {
                    v.active = false;
                }
            }

            outL[i] += mix * 0.25f;
            if (outR != outL) {
                outR[i] += mix * 0.25f;
            }
        }
    }

private:
    struct Voice {
        bool active{false};
        bool released{false};
        uint8_t pitch{60};
        double freqHz{440.0};
        double phase{0.0};
        float env{0.0f};
        float velocityGain{0.0f};
        float decayCoeff{0.9999f};
        float releaseCoeff{0.999f};
    };

    void triggerNote(uint8_t pitch, uint8_t velocity) noexcept {
        Voice* target = nullptr;
        for (auto& v : voices_) {
            if (!v.active) {
                target = &v;
                break;
            }
        }
        if (!target) {
            target = &voices_[0];
        }
        target->active = true;
        target->released = false;
        target->pitch = pitch;
        target->freqHz = 440.0 * std::pow(2.0, (static_cast<double>(pitch) - 69.0) / 12.0);
        target->phase = 0.0;
        target->env = 1.0f;
        target->velocityGain = static_cast<float>(velocity) / 127.0f;
        target->decayCoeff = static_cast<float>(std::exp(-1.8 / sampleRate_));
        target->releaseCoeff = static_cast<float>(std::exp(-22.0 / sampleRate_));
    }

    void releaseNote(uint8_t pitch) noexcept {
        for (auto& v : voices_) {
            if (v.active && v.pitch == pitch && !v.released) {
                v.released = true;
            }
        }
    }

    SampleRate sampleRate_{48000.0};
    std::array<Voice, kMaxVoices> voices_{};
};

/// Deterministic, zero-alloc GM Drum Kit synthesizer (Kick 36, Snare 38, Hi-Hat 42/46).
class AtlasDrumInstrument final : public dsp::IAudioProcessor {
public:
    [[nodiscard]] std::string_view name() const noexcept override { return "ATLAS Drums (Built-in)"; }
    [[nodiscard]] bool acceptsMidi() const noexcept override { return true; }
    [[nodiscard]] bool isInstrument() const noexcept override { return true; }

    void prepare(SampleRate sampleRate, BufferSize /*maxBlockSize*/, ChannelCount /*channels*/) override {
        sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
        reset();
    }

    void reset() noexcept override {
        kickEnv_ = 0.0f;
        kickPhase_ = 0.0;
        snareEnv_ = 0.0f;
        hatEnv_ = 0.0f;
        rngState_ = 0x12345678u;
    }

    void process(dsp::AudioBuffer& buffer, BufferSize numFrames) noexcept override {
        MidiBuffer empty;
        processWithMidi(buffer, empty, numFrames);
    }

    void processWithMidi(dsp::AudioBuffer& buffer,
                         const MidiBuffer& midiIn,
                         BufferSize numFrames) noexcept override {
        if (isBypassed() || numFrames == 0) return;

        constexpr double kTwoPi = 6.28318530717958647692;
        size_t evIdx = 0;
        const size_t evCount = midiIn.size();
        float* outL = buffer.channels() > 0 ? buffer.channelData(0) : nullptr;
        float* outR = buffer.channels() > 1 ? buffer.channelData(1) : outL;
        if (!outL) return;

        const float kickDecay = static_cast<float>(std::exp(-14.0 / sampleRate_));
        const float snareDecay = static_cast<float>(std::exp(-24.0 / sampleRate_));
        const float hatDecay = static_cast<float>(std::exp(-48.0 / sampleRate_));

        for (BufferSize i = 0; i < numFrames; ++i) {
            while (evIdx < evCount && midiIn[evIdx].sampleOffset <= i) {
                const auto& ev = midiIn[evIdx++];
                if (ev.isNoteOn()) {
                    const float vel = static_cast<float>(ev.data2) / 127.0f;
                    if (ev.data1 == 35 || ev.data1 == 36) {
                        kickEnv_ = vel;
                        kickPhase_ = 0.0;
                    } else if (ev.data1 == 38 || ev.data1 == 40) {
                        snareEnv_ = vel;
                    } else {
                        hatEnv_ = vel;
                    }
                }
            }

            // Deterministic xorshift32 noise (bit-exact across RT and Offline)
            rngState_ ^= rngState_ << 13;
            rngState_ ^= rngState_ >> 17;
            rngState_ ^= rngState_ << 5;
            const float noise = (static_cast<float>(rngState_ & 0xFFFFu) / 32768.0f) - 1.0f;

            float mix = 0.0f;
            if (kickEnv_ > 1e-5f) {
                const double freq = 52.0 + 110.0 * static_cast<double>(kickEnv_);
                mix += static_cast<float>(std::sin(kickPhase_)) * kickEnv_ * 0.7f;
                kickPhase_ += kTwoPi * freq / sampleRate_;
                kickEnv_ *= kickDecay;
            }
            if (snareEnv_ > 1e-5f) {
                mix += noise * snareEnv_ * 0.45f;
                snareEnv_ *= snareDecay;
            }
            if (hatEnv_ > 1e-5f) {
                mix += noise * hatEnv_ * 0.25f;
                hatEnv_ *= hatDecay;
            }

            outL[i] += mix;
            if (outR != outL) outR[i] += mix;
        }
    }

private:
    SampleRate sampleRate_{48000.0};
    float kickEnv_{0.0f};
    double kickPhase_{0.0};
    float snareEnv_{0.0f};
    float hatEnv_{0.0f};
    uint32_t rngState_{0x12345678u};
};

} // namespace atlas::midi
