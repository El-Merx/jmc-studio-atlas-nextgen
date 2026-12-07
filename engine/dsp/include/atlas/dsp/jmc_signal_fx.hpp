#pragma once

#include "atlas/dsp/delay_line.hpp"
#include "atlas/dsp/processor.hpp"

#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace atlas::dsp {

/// 1. JMC SIGNAL FX — 4-Band Stereo Parametric Equalizer
class ParametricEqProcessor final : public IAudioProcessor {
public:
    enum class BandType { LowShelf, Peak, HighShelf };

    struct BandParams {
        BandType type{BandType::Peak};
        float freqHz{1000.0f};
        float gainDb{0.0f};
        float q{0.707f};
        bool enabled{true};
    };

    ParametricEqProcessor();

    [[nodiscard]] std::string_view name() const noexcept override { return "JMC Parametric EQ"; }
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) override;
    void reset() noexcept override;
    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept override;

    void setBand(size_t index, const BandParams& params) noexcept;
    [[nodiscard]] BandParams band(size_t index) const noexcept;
    void applyPreset(const std::string& presetName) noexcept;

    [[nodiscard]] uint32_t getParameterCount() const noexcept override { return 12; }
    bool setParameterNormalized(uint32_t paramId, double value) noexcept override;
    [[nodiscard]] double getParameterNormalized(uint32_t paramId) const noexcept override;

private:
    struct AtomicBandParams {
        std::atomic<int> type{static_cast<int>(BandType::Peak)};
        std::atomic<float> freqHz{1000.0f};
        std::atomic<float> gainDb{0.0f};
        std::atomic<float> q{0.707f};
        std::atomic<bool> enabled{true};
    };

    struct BiquadState {
        double b0{1.0}, b1{0.0}, b2{0.0}, a1{0.0}, a2{0.0};
        double z1[2]{0.0, 0.0};
        double z2[2]{0.0, 0.0};
        bool enabled{true};
    };

    void updateCoeffsRT(size_t bandIdx) noexcept;

    std::atomic<SampleRate> sampleRate_{48000.0};
    std::array<AtomicBandParams, 4> bands_{};
    std::array<std::atomic<bool>, 4> coeffsDirty_{};
    std::array<BiquadState, 4> filters_{};
};

/// 2. JMC SIGNAL FX — Stereo-Linked Compressor with Parallel Dry/Wet
class CompressorProcessor final : public IAudioProcessor {
public:
    CompressorProcessor();

    [[nodiscard]] std::string_view name() const noexcept override { return "JMC Compressor"; }
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) override;
    void reset() noexcept override;
    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept override;

    void setParameters(float thresholdDb, float ratio, float attackMs, float releaseMs,
                       float makeupDb, float dryWet = 1.0f) noexcept;
    void applyPreset(const std::string& presetName) noexcept;
    [[nodiscard]] float gainReductionDb() const noexcept { return lastGrDb_.load(std::memory_order_relaxed); }

    [[nodiscard]] uint32_t getParameterCount() const noexcept override { return 6; }
    bool setParameterNormalized(uint32_t paramId, double value) noexcept override;
    [[nodiscard]] double getParameterNormalized(uint32_t paramId) const noexcept override;

private:
    SampleRate sampleRate_{48000.0};
    std::atomic<float> thresholdDb_{-18.0f};
    std::atomic<float> ratio_{4.0f};
    std::atomic<float> attackMs_{10.0f};
    std::atomic<float> releaseMs_{120.0f};
    std::atomic<float> makeupDb_{0.0f};
    std::atomic<float> dryWet_{1.0f};
    std::atomic<float> lastGrDb_{0.0f};
    float envDb_{-120.0f};
};

/// 3. JMC SIGNAL FX — Stereo-Linked Noise Gate
class NoiseGateProcessor final : public IAudioProcessor {
public:
    NoiseGateProcessor();

    [[nodiscard]] std::string_view name() const noexcept override { return "JMC Noise Gate"; }
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) override;
    void reset() noexcept override;
    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept override;

    void setParameters(float thresholdDb, float attackMs, float holdMs, float releaseMs, float rangeDb = -60.0f) noexcept;
    void applyPreset(const std::string& presetName) noexcept;

    [[nodiscard]] uint32_t getParameterCount() const noexcept override { return 5; }
    bool setParameterNormalized(uint32_t paramId, double value) noexcept override;
    [[nodiscard]] double getParameterNormalized(uint32_t paramId) const noexcept override;

private:
    SampleRate sampleRate_{48000.0};
    std::atomic<float> thresholdDb_{-45.0f};
    std::atomic<float> attackMs_{1.5f};
    std::atomic<float> holdMs_{40.0f};
    std::atomic<float> releaseMs_{120.0f};
    std::atomic<float> rangeDb_{-60.0f};
    float gateGain_{1.0f};
    uint32_t holdSamplesRemaining_{0};
};

/// 4. JMC SIGNAL FX — Split-Band Vocal De-Esser
class DeEsserProcessor final : public IAudioProcessor {
public:
    DeEsserProcessor();

    [[nodiscard]] std::string_view name() const noexcept override { return "JMC De-Esser"; }
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) override;
    void reset() noexcept override;
    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept override;

    void setParameters(float freqHz, float thresholdDb, float maxReductionDb) noexcept;
    void applyPreset(const std::string& presetName) noexcept;

    [[nodiscard]] uint32_t getParameterCount() const noexcept override { return 3; }
    bool setParameterNormalized(uint32_t paramId, double value) noexcept override;
    [[nodiscard]] double getParameterNormalized(uint32_t paramId) const noexcept override;

private:
    void updateSidechainFilterRT() noexcept;

    std::atomic<SampleRate> sampleRate_{48000.0};
    std::atomic<float> freqHz_{6500.0f};
    std::atomic<float> thresholdDb_{-22.0f};
    std::atomic<float> maxReductionDb_{10.0f};
    std::atomic<bool> coeffDirty_{true};
    double b0_{1.0}, b1_{0.0}, b2_{0.0}, a1_{0.0}, a2_{0.0};
    double scZ1_[2]{0.0, 0.0};
    double scZ2_[2]{0.0, 0.0};
    float env_{0.0f};
};

/// 5. JMC SIGNAL FX — Stereo Feedback Delay with Damping & Dry/Wet
class DelayProcessor final : public IAudioProcessor {
public:
    DelayProcessor();

    [[nodiscard]] std::string_view name() const noexcept override { return "JMC Delay"; }
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) override;
    void reset() noexcept override;
    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept override;

    void setParameters(float delayMsL, float delayMsR, float feedback, float dampingHz, float dryWet) noexcept;
    void applyPreset(const std::string& presetName) noexcept;

    [[nodiscard]] uint32_t getParameterCount() const noexcept override { return 5; }
    bool setParameterNormalized(uint32_t paramId, double value) noexcept override;
    [[nodiscard]] double getParameterNormalized(uint32_t paramId) const noexcept override;

private:
    SampleRate sampleRate_{48000.0};
    std::atomic<float> delayMsL_{250.0f};
    std::atomic<float> delayMsR_{375.0f};
    std::atomic<float> feedback_{0.35f};
    std::atomic<float> dampingHz_{6000.0f};
    std::atomic<float> dryWet_{0.25f};

    std::vector<float> bufL_;
    std::vector<float> bufR_;
    size_t writePos_{0};
    float lpL_{0.0f};
    float lpR_{0.0f};
};

/// 6. JMC SIGNAL FX — Algorithmic Stereo Reverb (8 Parallel Combs + 4 Series Allpass)
class ReverbProcessor final : public IAudioProcessor {
public:
    ReverbProcessor();

    [[nodiscard]] std::string_view name() const noexcept override { return "JMC Reverb"; }
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) override;
    void reset() noexcept override;
    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept override;

    void setParameters(float roomSize, float damping, float width, float dryWet) noexcept;
    void applyPreset(const std::string& presetName) noexcept;

    [[nodiscard]] uint32_t getParameterCount() const noexcept override { return 4; }
    bool setParameterNormalized(uint32_t paramId, double value) noexcept override;
    [[nodiscard]] double getParameterNormalized(uint32_t paramId) const noexcept override;

private:
    struct Comb {
        std::vector<float> buf;
        size_t idx{0};
        float filterStore{0.0f};
        float process(float in, float fb, float damp1, float damp2) noexcept {
            const float out = buf[idx];
            filterStore = (out * damp2) + (filterStore * damp1);
            buf[idx] = in + (filterStore * fb);
            if (++idx >= buf.size()) idx = 0;
            return out;
        }
    };
    struct Allpass {
        std::vector<float> buf;
        size_t idx{0};
        float process(float in) noexcept {
            const float bufOut = buf[idx];
            const float out = -in + bufOut;
            buf[idx] = in + (bufOut * 0.5f);
            if (++idx >= buf.size()) idx = 0;
            return out;
        }
    };

    SampleRate sampleRate_{48000.0};
    std::atomic<float> roomSize_{0.65f};
    std::atomic<float> damping_{0.45f};
    std::atomic<float> width_{0.85f};
    std::atomic<float> dryWet_{0.25f};

    std::array<Comb, 8> combsL_{};
    std::array<Comb, 8> combsR_{};
    std::array<Allpass, 4> allpassL_{};
    std::array<Allpass, 4> allpassR_{};
};

/// 7. JMC SIGNAL FX — Lookahead Brickwall Limiter (reports exact lookahead latency for PDC)
class LimiterProcessor final : public IAudioProcessor {
public:
    explicit LimiterProcessor(uint32_t lookaheadSamples = 64);

    [[nodiscard]] std::string_view name() const noexcept override { return "JMC Limiter"; }
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) override;
    void reset() noexcept override;
    [[nodiscard]] uint32_t getLatencySamples() const noexcept override {
        return isBypassed() ? 0 : lookaheadSamples_;
    }
    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept override;

    void setParameters(float ceilingDb, float driveDb, float releaseMs) noexcept;
    void applyPreset(const std::string& presetName) noexcept;

    [[nodiscard]] uint32_t getParameterCount() const noexcept override { return 3; }
    bool setParameterNormalized(uint32_t paramId, double value) noexcept override;
    [[nodiscard]] double getParameterNormalized(uint32_t paramId) const noexcept override;

private:
    SampleRate sampleRate_{48000.0};
    uint32_t lookaheadSamples_{64};
    std::atomic<float> ceilingDb_{-0.3f};
    std::atomic<float> driveDb_{0.0f};
    std::atomic<float> releaseMs_{60.0f};
    DelayLine lookaheadDelay_;
    float gainSmooth_{1.0f};
    std::vector<float> capRing_;
    uint64_t absPos_{0};
};

/// Factory creating the complete default JMC SIGNAL FX channel strip (all 7 effects,
/// initially bypassed by default per Section 5, reorderable by the mixer).
std::vector<std::shared_ptr<IAudioProcessor>> createDefaultJmcSignalFxChain(bool initiallyBypassed = true);

} // namespace atlas::dsp
