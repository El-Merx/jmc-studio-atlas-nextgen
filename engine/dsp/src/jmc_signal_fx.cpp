#include "atlas/dsp/jmc_signal_fx.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

namespace atlas::dsp {

namespace {
constexpr double kPi = 3.14159265358979323846;

inline float dbToLinear(float db) noexcept {
    return std::pow(10.0f, db * 0.05f);
}

inline float linearToDb(float lin) noexcept {
    return lin > 1e-6f ? 20.0f * std::log10(lin) : -120.0f;
}
} // namespace

// ============================================================================
// 1. ParametricEqProcessor
// ============================================================================
ParametricEqProcessor::ParametricEqProcessor() {
    setBand(0, BandParams{BandType::LowShelf, 100.0f, 0.0f, 0.707f, true});
    setBand(1, BandParams{BandType::Peak, 400.0f, 0.0f, 1.0f, true});
    setBand(2, BandParams{BandType::Peak, 2500.0f, 0.0f, 1.0f, true});
    setBand(3, BandParams{BandType::HighShelf, 8000.0f, 0.0f, 0.707f, true});
}

void ParametricEqProcessor::prepare(SampleRate sampleRate, BufferSize, ChannelCount) {
    sampleRate_.store(sampleRate > 0.0 ? sampleRate : 48000.0, std::memory_order_release);
    for (size_t b = 0; b < 4; ++b) {
        coeffsDirty_[b].store(false, std::memory_order_release);
        updateCoeffsRT(b);
    }
    reset();
}

void ParametricEqProcessor::reset() noexcept {
    for (auto& f : filters_) {
        f.z1[0] = f.z1[1] = 0.0;
        f.z2[0] = f.z2[1] = 0.0;
    }
}

void ParametricEqProcessor::setBand(size_t index, const BandParams& params) noexcept {
    if (index >= 4) return;
    bands_[index].type.store(static_cast<int>(params.type), std::memory_order_relaxed);
    bands_[index].freqHz.store(params.freqHz, std::memory_order_relaxed);
    bands_[index].gainDb.store(params.gainDb, std::memory_order_relaxed);
    bands_[index].q.store(params.q, std::memory_order_relaxed);
    bands_[index].enabled.store(params.enabled, std::memory_order_relaxed);
    coeffsDirty_[index].store(true, std::memory_order_release);
}

ParametricEqProcessor::BandParams ParametricEqProcessor::band(size_t index) const noexcept {
    if (index >= 4) return BandParams{};
    BandParams p;
    p.type = static_cast<BandType>(bands_[index].type.load(std::memory_order_acquire));
    p.freqHz = bands_[index].freqHz.load(std::memory_order_acquire);
    p.gainDb = bands_[index].gainDb.load(std::memory_order_acquire);
    p.q = bands_[index].q.load(std::memory_order_acquire);
    p.enabled = bands_[index].enabled.load(std::memory_order_acquire);
    return p;
}

void ParametricEqProcessor::applyPreset(const std::string& presetName) noexcept {
    if (presetName == "Vocal Presence") {
        setBand(0, {BandType::LowShelf, 100.0f, -3.0f, 0.707f, true});
        setBand(1, {BandType::Peak, 350.0f, -2.0f, 1.2f, true});
        setBand(2, {BandType::Peak, 3200.0f, 3.0f, 1.0f, true});
        setBand(3, {BandType::HighShelf, 10000.0f, 2.5f, 0.707f, true});
    } else if (presetName == "Warm Bass") {
        setBand(0, {BandType::LowShelf, 90.0f, 4.0f, 0.707f, true});
        setBand(1, {BandType::Peak, 250.0f, -2.0f, 1.0f, true});
        setBand(2, {BandType::Peak, 1800.0f, 1.5f, 1.0f, true});
        setBand(3, {BandType::HighShelf, 7000.0f, -2.0f, 0.707f, true});
    } else {
        for (size_t i = 0; i < 4; ++i) {
            bands_[i].gainDb.store(0.0f, std::memory_order_relaxed);
            coeffsDirty_[i].store(true, std::memory_order_release);
        }
    }
}

void ParametricEqProcessor::updateCoeffsRT(size_t bandIdx) noexcept {
    const auto& p = bands_[bandIdx];
    auto& f = filters_[bandIdx];
    f.enabled = p.enabled.load(std::memory_order_relaxed);
    const auto btype = static_cast<BandType>(p.type.load(std::memory_order_relaxed));
    const double sr = std::max(1.0, sampleRate_.load(std::memory_order_relaxed));
    const double freq = std::clamp(static_cast<double>(p.freqHz.load(std::memory_order_relaxed)), 20.0, sr * 0.45);
    const double q = std::clamp(static_cast<double>(p.q.load(std::memory_order_relaxed)), 0.1, 18.0);
    const double gainDb = static_cast<double>(p.gainDb.load(std::memory_order_relaxed));
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = 2.0 * kPi * freq / sr;
    const double cosw = std::cos(w0);
    const double sinw = std::sin(w0);
    const double alpha = sinw / (2.0 * q);

    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a0 = 1.0, a1 = 0.0, a2 = 0.0;
    if (btype == BandType::Peak) {
        b0 = 1.0 + alpha * A;
        b1 = -2.0 * cosw;
        b2 = 1.0 - alpha * A;
        a0 = 1.0 + alpha / A;
        a1 = -2.0 * cosw;
        a2 = 1.0 - alpha / A;
    } else if (btype == BandType::LowShelf) {
        const double twoSqrtAAlpha = 2.0 * std::sqrt(A) * alpha;
        b0 = A * ((A + 1.0) - (A - 1.0) * cosw + twoSqrtAAlpha);
        b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cosw);
        b2 = A * ((A + 1.0) - (A - 1.0) * cosw - twoSqrtAAlpha);
        a0 = (A + 1.0) + (A - 1.0) * cosw + twoSqrtAAlpha;
        a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cosw);
        a2 = (A + 1.0) + (A - 1.0) * cosw - twoSqrtAAlpha;
    } else {
        const double twoSqrtAAlpha = 2.0 * std::sqrt(A) * alpha;
        b0 = A * ((A + 1.0) + (A - 1.0) * cosw + twoSqrtAAlpha);
        b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cosw);
        b2 = A * ((A + 1.0) + (A - 1.0) * cosw - twoSqrtAAlpha);
        a0 = (A + 1.0) - (A - 1.0) * cosw + twoSqrtAAlpha;
        a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cosw);
        a2 = (A + 1.0) - (A - 1.0) * cosw - twoSqrtAAlpha;
    }

    f.b0 = b0 / a0;
    f.b1 = b1 / a0;
    f.b2 = b2 / a0;
    f.a1 = a1 / a0;
    f.a2 = a2 / a0;
}

bool ParametricEqProcessor::setParameterNormalized(uint32_t paramId, double value) noexcept {
    if (paramId >= 12) return false;
    const size_t b = paramId / 3;
    const uint32_t sub = paramId % 3;
    const double v = std::clamp(value, 0.0, 1.0);
    if (sub == 0) bands_[b].freqHz.store(static_cast<float>(20.0 * std::pow(1000.0, v)), std::memory_order_relaxed);
    else if (sub == 1) bands_[b].gainDb.store(static_cast<float>(-18.0 + 36.0 * v), std::memory_order_relaxed);
    else bands_[b].q.store(static_cast<float>(0.2 + 9.8 * v), std::memory_order_relaxed);
    coeffsDirty_[b].store(true, std::memory_order_release);
    return true;
}

double ParametricEqProcessor::getParameterNormalized(uint32_t paramId) const noexcept {
    if (paramId >= 12) return 0.0;
    const size_t b = paramId / 3;
    const uint32_t sub = paramId % 3;
    if (sub == 0) return std::log(std::max(20.0, static_cast<double>(bands_[b].freqHz.load(std::memory_order_acquire))) / 20.0) / std::log(1000.0);
    if (sub == 1) return (static_cast<double>(bands_[b].gainDb.load(std::memory_order_acquire)) + 18.0) / 36.0;
    return (static_cast<double>(bands_[b].q.load(std::memory_order_acquire)) - 0.2) / 9.8;
}

void ParametricEqProcessor::process(AudioBuffer& buffer, BufferSize numFrames) noexcept {
    if (isBypassed() || numFrames == 0) return;
    const ChannelCount chCount = std::min<ChannelCount>(2, buffer.channels());
    for (size_t b = 0; b < 4; ++b) {
        if (coeffsDirty_[b].exchange(false, std::memory_order_acq_rel)) {
            updateCoeffsRT(b);
        }
        if (!filters_[b].enabled ||
            std::fabs(bands_[b].gainDb.load(std::memory_order_relaxed)) < 1e-4f) {
            continue;
        }
        auto& f = filters_[b];
        for (ChannelCount c = 0; c < chCount; ++c) {
            float* data = buffer.channelData(c);
            double z1 = f.z1[c];
            double z2 = f.z2[c];
            for (BufferSize i = 0; i < numFrames; ++i) {
                const double x = static_cast<double>(data[i]);
                const double y = f.b0 * x + z1;
                z1 = f.b1 * x - f.a1 * y + z2;
                z2 = f.b2 * x - f.a2 * y;
                data[i] = static_cast<float>(y);
            }
            f.z1[c] = z1;
            f.z2[c] = z2;
        }
    }
}

// ============================================================================
// 2. CompressorProcessor
// ============================================================================
CompressorProcessor::CompressorProcessor() = default;

void CompressorProcessor::prepare(SampleRate sampleRate, BufferSize, ChannelCount) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    reset();
}

void CompressorProcessor::reset() noexcept {
    envDb_ = 0.0f;
    lastGrDb_.store(0.0f, std::memory_order_relaxed);
}

void CompressorProcessor::setParameters(float thresholdDb, float ratio, float attackMs,
                                        float releaseMs, float makeupDb, float dryWet) noexcept {
    thresholdDb_.store(std::clamp(thresholdDb, -60.0f, 0.0f), std::memory_order_release);
    ratio_.store(std::clamp(ratio, 1.0f, 20.0f), std::memory_order_release);
    attackMs_.store(std::clamp(attackMs, 0.2f, 200.0f), std::memory_order_release);
    releaseMs_.store(std::clamp(releaseMs, 10.0f, 2000.0f), std::memory_order_release);
    makeupDb_.store(std::clamp(makeupDb, -12.0f, 24.0f), std::memory_order_release);
    dryWet_.store(std::clamp(dryWet, 0.0f, 1.0f), std::memory_order_release);
}

void CompressorProcessor::applyPreset(const std::string& presetName) noexcept {
    if (presetName == "Vocal Smooth") setParameters(-20.0f, 3.5f, 8.0f, 110.0f, 3.0f, 1.0f);
    else if (presetName == "Drum Punch") setParameters(-16.0f, 5.0f, 15.0f, 80.0f, 4.0f, 0.8f);
    else if (presetName == "Bus Glue") setParameters(-14.0f, 2.0f, 20.0f, 150.0f, 1.5f, 1.0f);
}

bool CompressorProcessor::setParameterNormalized(uint32_t paramId, double value) noexcept {
    const float v = static_cast<float>(std::clamp(value, 0.0, 1.0));
    switch (paramId) {
        case 0: thresholdDb_.store(-60.0f + 60.0f * v, std::memory_order_release); return true;
        case 1: ratio_.store(1.0f + 19.0f * v, std::memory_order_release); return true;
        case 2: attackMs_.store(0.2f + 199.8f * v, std::memory_order_release); return true;
        case 3: releaseMs_.store(10.0f + 1990.0f * v, std::memory_order_release); return true;
        case 4: makeupDb_.store(-12.0f + 36.0f * v, std::memory_order_release); return true;
        case 5: dryWet_.store(v, std::memory_order_release); return true;
        default: return false;
    }
}

double CompressorProcessor::getParameterNormalized(uint32_t paramId) const noexcept {
    switch (paramId) {
        case 0: return (thresholdDb_.load(std::memory_order_acquire) + 60.0f) / 60.0f;
        case 1: return (ratio_.load(std::memory_order_acquire) - 1.0f) / 19.0f;
        case 2: return (attackMs_.load(std::memory_order_acquire) - 0.2f) / 199.8f;
        case 3: return (releaseMs_.load(std::memory_order_acquire) - 10.0f) / 1990.0f;
        case 4: return (makeupDb_.load(std::memory_order_acquire) + 12.0f) / 36.0f;
        case 5: return dryWet_.load(std::memory_order_acquire);
        default: return 0.0;
    }
}

void CompressorProcessor::process(AudioBuffer& buffer, BufferSize numFrames) noexcept {
    if (isBypassed() || numFrames == 0 || buffer.channels() == 0) return;

    const float thresh = thresholdDb_.load(std::memory_order_acquire);
    const float ratio = ratio_.load(std::memory_order_acquire);
    const float attCoeff = std::exp(-1.0f / static_cast<float>(sampleRate_ * attackMs_.load(std::memory_order_acquire) * 0.001));
    const float relCoeff = std::exp(-1.0f / static_cast<float>(sampleRate_ * releaseMs_.load(std::memory_order_acquire) * 0.001));
    const float makeupLin = dbToLinear(makeupDb_.load(std::memory_order_acquire));
    const float wet = dryWet_.load(std::memory_order_acquire);
    const float dry = 1.0f - wet;

    float* l = buffer.channelData(0);
    float* r = buffer.channels() > 1 ? buffer.channelData(1) : nullptr;
    float worstGr = 0.0f;

    for (BufferSize i = 0; i < numFrames; ++i) {
        const float peak = r ? std::max(std::fabs(l[i]), std::fabs(r[i])) : std::fabs(l[i]);
        const float inDb = linearToDb(peak);
        const float overDb = std::max(0.0f, inDb - thresh);
        const float coeff = (overDb > envDb_) ? attCoeff : relCoeff;
        envDb_ = coeff * envDb_ + (1.0f - coeff) * overDb;

        const float grDb = -envDb_ * (1.0f - (1.0f / ratio));
        if (grDb < worstGr) worstGr = grDb;

        const float g = dbToLinear(grDb) * makeupLin;
        l[i] = l[i] * dry + (l[i] * g) * wet;
        if (r) r[i] = r[i] * dry + (r[i] * g) * wet;
    }
    lastGrDb_.store(worstGr, std::memory_order_relaxed);
}

// ============================================================================
// 3. NoiseGateProcessor
// ============================================================================
NoiseGateProcessor::NoiseGateProcessor() = default;

void NoiseGateProcessor::prepare(SampleRate sampleRate, BufferSize, ChannelCount) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    reset();
}

void NoiseGateProcessor::reset() noexcept {
    gateGain_ = 1.0f;
    holdSamplesRemaining_ = 0;
}

void NoiseGateProcessor::setParameters(float thresholdDb, float attackMs, float holdMs,
                                       float releaseMs, float rangeDb) noexcept {
    thresholdDb_.store(std::clamp(thresholdDb, -80.0f, 0.0f), std::memory_order_release);
    attackMs_.store(std::clamp(attackMs, 0.1f, 50.0f), std::memory_order_release);
    holdMs_.store(std::clamp(holdMs, 0.0f, 500.0f), std::memory_order_release);
    releaseMs_.store(std::clamp(releaseMs, 5.0f, 1000.0f), std::memory_order_release);
    rangeDb_.store(std::clamp(rangeDb, -90.0f, 0.0f), std::memory_order_release);
}

void NoiseGateProcessor::applyPreset(const std::string& presetName) noexcept {
    if (presetName == "Vocal Clean") setParameters(-42.0f, 2.0f, 50.0f, 140.0f, -40.0f);
    else if (presetName == "Tight Drums") setParameters(-30.0f, 0.5f, 25.0f, 70.0f, -60.0f);
}

bool NoiseGateProcessor::setParameterNormalized(uint32_t paramId, double value) noexcept {
    const float v = static_cast<float>(std::clamp(value, 0.0, 1.0));
    switch (paramId) {
        case 0: thresholdDb_.store(-80.0f + 80.0f * v, std::memory_order_release); return true;
        case 1: attackMs_.store(0.1f + 49.9f * v, std::memory_order_release); return true;
        case 2: holdMs_.store(500.0f * v, std::memory_order_release); return true;
        case 3: releaseMs_.store(5.0f + 995.0f * v, std::memory_order_release); return true;
        case 4: rangeDb_.store(-90.0f + 90.0f * v, std::memory_order_release); return true;
        default: return false;
    }
}

double NoiseGateProcessor::getParameterNormalized(uint32_t paramId) const noexcept {
    switch (paramId) {
        case 0: return (thresholdDb_.load(std::memory_order_acquire) + 80.0f) / 80.0f;
        case 1: return (attackMs_.load(std::memory_order_acquire) - 0.1f) / 49.9f;
        case 2: return holdMs_.load(std::memory_order_acquire) / 500.0f;
        case 3: return (releaseMs_.load(std::memory_order_acquire) - 5.0f) / 995.0f;
        case 4: return (rangeDb_.load(std::memory_order_acquire) + 90.0f) / 90.0f;
        default: return 0.0;
    }
}

void NoiseGateProcessor::process(AudioBuffer& buffer, BufferSize numFrames) noexcept {
    if (isBypassed() || numFrames == 0 || buffer.channels() == 0) return;

    const float threshLin = dbToLinear(thresholdDb_.load(std::memory_order_acquire));
    const float floorLin = dbToLinear(rangeDb_.load(std::memory_order_acquire));
    const uint32_t holdSamples = static_cast<uint32_t>(sampleRate_ * holdMs_.load(std::memory_order_acquire) * 0.001);
    const float attStep = 1.0f / std::max(1.0f, static_cast<float>(sampleRate_ * attackMs_.load(std::memory_order_acquire) * 0.001));
    const float relStep = 1.0f / std::max(1.0f, static_cast<float>(sampleRate_ * releaseMs_.load(std::memory_order_acquire) * 0.001));

    float* l = buffer.channelData(0);
    float* r = buffer.channels() > 1 ? buffer.channelData(1) : nullptr;

    for (BufferSize i = 0; i < numFrames; ++i) {
        const float peak = r ? std::max(std::fabs(l[i]), std::fabs(r[i])) : std::fabs(l[i]);
        if (peak >= threshLin) {
            holdSamplesRemaining_ = holdSamples;
            gateGain_ = std::min(1.0f, gateGain_ + attStep);
        } else if (holdSamplesRemaining_ > 0) {
            --holdSamplesRemaining_;
        } else {
            gateGain_ = std::max(floorLin, gateGain_ - relStep);
        }
        l[i] *= gateGain_;
        if (r) r[i] *= gateGain_;
    }
}

// ============================================================================
// 4. DeEsserProcessor
// ============================================================================
DeEsserProcessor::DeEsserProcessor() = default;

void DeEsserProcessor::prepare(SampleRate sampleRate, BufferSize, ChannelCount) {
    sampleRate_.store(sampleRate > 0.0 ? sampleRate : 48000.0, std::memory_order_release);
    coeffDirty_.store(false, std::memory_order_release);
    updateSidechainFilterRT();
    reset();
}

void DeEsserProcessor::reset() noexcept {
    scZ1_[0] = scZ1_[1] = 0.0;
    scZ2_[0] = scZ2_[1] = 0.0;
    env_ = 0.0f;
}

void DeEsserProcessor::setParameters(float freqHz, float thresholdDb, float maxReductionDb) noexcept {
    freqHz_.store(std::clamp(freqHz, 3000.0f, 12000.0f), std::memory_order_relaxed);
    thresholdDb_.store(std::clamp(thresholdDb, -50.0f, 0.0f), std::memory_order_release);
    maxReductionDb_.store(std::clamp(maxReductionDb, 0.0f, 24.0f), std::memory_order_release);
    coeffDirty_.store(true, std::memory_order_release);
}

void DeEsserProcessor::applyPreset(const std::string& presetName) noexcept {
    if (presetName == "Male Vocal") setParameters(5800.0f, -24.0f, 8.0f);
    else if (presetName == "Female Vocal") setParameters(7200.0f, -22.0f, 10.0f);
}

void DeEsserProcessor::updateSidechainFilterRT() noexcept {
    const double sr = std::max(1.0, sampleRate_.load(std::memory_order_relaxed));
    const double f = std::clamp(static_cast<double>(freqHz_.load(std::memory_order_relaxed)), 3000.0, sr * 0.45);
    const double w0 = 2.0 * kPi * f / sr;
    const double alpha = std::sin(w0) / (2.0 * 2.0); // Q = 2.0 bandpass
    const double a0 = 1.0 + alpha;
    b0_ = alpha / a0;
    b1_ = 0.0;
    b2_ = -alpha / a0;
    a1_ = (-2.0 * std::cos(w0)) / a0;
    a2_ = (1.0 - alpha) / a0;
}

bool DeEsserProcessor::setParameterNormalized(uint32_t paramId, double value) noexcept {
    const float v = static_cast<float>(std::clamp(value, 0.0, 1.0));
    if (paramId == 0) {
        freqHz_.store(3000.0f + 9000.0f * v, std::memory_order_relaxed);
        coeffDirty_.store(true, std::memory_order_release);
        return true;
    }
    if (paramId == 1) { thresholdDb_.store(-50.0f + 50.0f * v, std::memory_order_release); return true; }
    if (paramId == 2) { maxReductionDb_.store(24.0f * v, std::memory_order_release); return true; }
    return false;
}

double DeEsserProcessor::getParameterNormalized(uint32_t paramId) const noexcept {
    if (paramId == 0) return (freqHz_.load(std::memory_order_acquire) - 3000.0f) / 9000.0f;
    if (paramId == 1) return (thresholdDb_.load(std::memory_order_acquire) + 50.0f) / 50.0f;
    if (paramId == 2) return maxReductionDb_.load(std::memory_order_acquire) / 24.0f;
    return 0.0;
}

void DeEsserProcessor::process(AudioBuffer& buffer, BufferSize numFrames) noexcept {
    if (isBypassed() || numFrames == 0 || buffer.channels() == 0) return;
    if (coeffDirty_.exchange(false, std::memory_order_acq_rel)) {
        updateSidechainFilterRT();
    }

    const double sr = std::max(1.0, sampleRate_.load(std::memory_order_relaxed));
    const float threshLin = dbToLinear(thresholdDb_.load(std::memory_order_acquire));
    const float maxRedDb = maxReductionDb_.load(std::memory_order_acquire);
    const float att = std::exp(-1.0f / static_cast<float>(sr * 0.002));
    const float rel = std::exp(-1.0f / static_cast<float>(sr * 0.040));

    float* l = buffer.channelData(0);
    float* r = buffer.channels() > 1 ? buffer.channelData(1) : nullptr;

    for (BufferSize i = 0; i < numFrames; ++i) {
        const double xL = static_cast<double>(l[i]);
        const double sibL = b0_ * xL + scZ1_[0];
        scZ1_[0] = b1_ * xL - a1_ * sibL + scZ2_[0];
        scZ2_[0] = b2_ * xL - a2_ * sibL;

        double sibR = sibL;
        if (r) {
            const double xR = static_cast<double>(r[i]);
            sibR = b0_ * xR + scZ1_[1];
            scZ1_[1] = b1_ * xR - a1_ * sibR + scZ2_[1];
            scZ2_[1] = b2_ * xR - a2_ * sibR;
        }

        const float sibPeak = static_cast<float>(std::max(std::fabs(sibL), std::fabs(sibR)));
        const float c = sibPeak > env_ ? att : rel;
        env_ = c * env_ + (1.0f - c) * sibPeak;

        if (env_ > threshLin && threshLin > 1e-6f) {
            const float overDb = linearToDb(env_ / threshLin);
            const float redDb = std::min(maxRedDb, overDb * 0.75f);
            const float atten = 1.0f - dbToLinear(-redDb);
            l[i] -= static_cast<float>(sibL) * atten;
            if (r) r[i] -= static_cast<float>(sibR) * atten;
        }
    }
}

// ============================================================================
// 5. DelayProcessor
// ============================================================================
DelayProcessor::DelayProcessor() = default;

void DelayProcessor::prepare(SampleRate sampleRate, BufferSize, ChannelCount) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    const size_t maxSamples = static_cast<size_t>(sampleRate_ * 2.0) + 1; // up to 2000 ms
    bufL_.assign(maxSamples, 0.0f);
    bufR_.assign(maxSamples, 0.0f);
    reset();
}

void DelayProcessor::reset() noexcept {
    std::fill(bufL_.begin(), bufL_.end(), 0.0f);
    std::fill(bufR_.begin(), bufR_.end(), 0.0f);
    writePos_ = 0;
    lpL_ = lpR_ = 0.0f;
}

void DelayProcessor::setParameters(float delayMsL, float delayMsR, float feedback, float dampingHz, float dryWet) noexcept {
    delayMsL_.store(std::clamp(delayMsL, 1.0f, 1900.0f), std::memory_order_release);
    delayMsR_.store(std::clamp(delayMsR, 1.0f, 1900.0f), std::memory_order_release);
    feedback_.store(std::clamp(feedback, 0.0f, 0.92f), std::memory_order_release);
    dampingHz_.store(std::clamp(dampingHz, 500.0f, 18000.0f), std::memory_order_release);
    dryWet_.store(std::clamp(dryWet, 0.0f, 1.0f), std::memory_order_release);
}

void DelayProcessor::applyPreset(const std::string& presetName) noexcept {
    if (presetName == "Slapback") setParameters(95.0f, 110.0f, 0.15f, 5000.0f, 0.25f);
    else if (presetName == "Stereo Eighth") setParameters(250.0f, 375.0f, 0.42f, 4500.0f, 0.28f);
    else if (presetName == "Ambient Dub") setParameters(375.0f, 500.0f, 0.65f, 3200.0f, 0.35f);
}

bool DelayProcessor::setParameterNormalized(uint32_t paramId, double value) noexcept {
    const float v = static_cast<float>(std::clamp(value, 0.0, 1.0));
    switch (paramId) {
        case 0: delayMsL_.store(1.0f + 1899.0f * v, std::memory_order_release); return true;
        case 1: delayMsR_.store(1.0f + 1899.0f * v, std::memory_order_release); return true;
        case 2: feedback_.store(0.92f * v, std::memory_order_release); return true;
        case 3: dampingHz_.store(500.0f + 17500.0f * v, std::memory_order_release); return true;
        case 4: dryWet_.store(v, std::memory_order_release); return true;
        default: return false;
    }
}

double DelayProcessor::getParameterNormalized(uint32_t paramId) const noexcept {
    switch (paramId) {
        case 0: return (delayMsL_.load(std::memory_order_acquire) - 1.0f) / 1899.0f;
        case 1: return (delayMsR_.load(std::memory_order_acquire) - 1.0f) / 1899.0f;
        case 2: return feedback_.load(std::memory_order_acquire) / 0.92f;
        case 3: return (dampingHz_.load(std::memory_order_acquire) - 500.0f) / 17500.0f;
        case 4: return dryWet_.load(std::memory_order_acquire);
        default: return 0.0;
    }
}

void DelayProcessor::process(AudioBuffer& buffer, BufferSize numFrames) noexcept {
    if (isBypassed() || numFrames == 0 || bufL_.empty() || buffer.channels() == 0) return;

    const size_t cap = bufL_.size();
    const size_t dL = std::min<size_t>(cap - 1, std::max<size_t>(1, static_cast<size_t>(sampleRate_ * delayMsL_.load(std::memory_order_acquire) * 0.001)));
    const size_t dR = std::min<size_t>(cap - 1, std::max<size_t>(1, static_cast<size_t>(sampleRate_ * delayMsR_.load(std::memory_order_acquire) * 0.001)));
    const float fb = feedback_.load(std::memory_order_acquire);
    const float wet = dryWet_.load(std::memory_order_acquire);
    const float dry = 1.0f - wet;
    const float lpAlpha = static_cast<float>(1.0 - std::exp(-2.0 * kPi * dampingHz_.load(std::memory_order_acquire) / sampleRate_));

    float* l = buffer.channelData(0);
    float* r = buffer.channels() > 1 ? buffer.channelData(1) : nullptr;

    for (BufferSize i = 0; i < numFrames; ++i) {
        const size_t rL = (writePos_ + cap - dL) % cap;
        const size_t rR = (writePos_ + cap - dR) % cap;

        const float tapL = bufL_[rL];
        const float tapR = bufR_[rR];
        lpL_ += lpAlpha * (tapL - lpL_);
        lpR_ += lpAlpha * (tapR - lpR_);

        const float inL = l[i];
        const float inR = r ? r[i] : inL;

        bufL_[writePos_] = inL + lpL_ * fb;
        bufR_[writePos_] = inR + lpR_ * fb;

        l[i] = inL * dry + tapL * wet;
        if (r) r[i] = inR * dry + tapR * wet;

        if (++writePos_ >= cap) writePos_ = 0;
    }
}

// ============================================================================
// 6. ReverbProcessor (Freeverb-inspired Schroeder stereo reverb)
// ============================================================================
ReverbProcessor::ReverbProcessor() = default;

void ReverbProcessor::prepare(SampleRate sampleRate, BufferSize, ChannelCount) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    const double scale = sampleRate_ / 44100.0;
    constexpr std::array<int, 8> kCombTunings = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
    constexpr std::array<int, 4> kAllpassTunings = {556, 441, 341, 225};
    constexpr int kStereoSpread = 23;

    for (size_t i = 0; i < 8; ++i) {
        combsL_[i].buf.assign(static_cast<size_t>(std::max(16.0, kCombTunings[i] * scale)), 0.0f);
        combsR_[i].buf.assign(static_cast<size_t>(std::max(16.0, (kCombTunings[i] + kStereoSpread) * scale)), 0.0f);
    }
    for (size_t i = 0; i < 4; ++i) {
        allpassL_[i].buf.assign(static_cast<size_t>(std::max(16.0, kAllpassTunings[i] * scale)), 0.0f);
        allpassR_[i].buf.assign(static_cast<size_t>(std::max(16.0, (kAllpassTunings[i] + kStereoSpread) * scale)), 0.0f);
    }
    reset();
}

void ReverbProcessor::reset() noexcept {
    for (size_t i = 0; i < 8; ++i) {
        std::fill(combsL_[i].buf.begin(), combsL_[i].buf.end(), 0.0f);
        std::fill(combsR_[i].buf.begin(), combsR_[i].buf.end(), 0.0f);
        combsL_[i].idx = combsR_[i].idx = 0;
        combsL_[i].filterStore = combsR_[i].filterStore = 0.0f;
    }
    for (size_t i = 0; i < 4; ++i) {
        std::fill(allpassL_[i].buf.begin(), allpassL_[i].buf.end(), 0.0f);
        std::fill(allpassR_[i].buf.begin(), allpassR_[i].buf.end(), 0.0f);
        allpassL_[i].idx = allpassR_[i].idx = 0;
    }
}

void ReverbProcessor::setParameters(float roomSize, float damping, float width, float dryWet) noexcept {
    roomSize_.store(std::clamp(roomSize, 0.0f, 1.0f), std::memory_order_release);
    damping_.store(std::clamp(damping, 0.0f, 1.0f), std::memory_order_release);
    width_.store(std::clamp(width, 0.0f, 1.0f), std::memory_order_release);
    dryWet_.store(std::clamp(dryWet, 0.0f, 1.0f), std::memory_order_release);
}

void ReverbProcessor::applyPreset(const std::string& presetName) noexcept {
    if (presetName == "Studio Room") setParameters(0.45f, 0.55f, 0.8f, 0.18f);
    else if (presetName == "Vocal Plate") setParameters(0.72f, 0.35f, 0.9f, 0.24f);
    else if (presetName == "Concert Hall") setParameters(0.88f, 0.25f, 1.0f, 0.32f);
}

bool ReverbProcessor::setParameterNormalized(uint32_t paramId, double value) noexcept {
    const float v = static_cast<float>(std::clamp(value, 0.0, 1.0));
    if (paramId == 0) { roomSize_.store(v, std::memory_order_release); return true; }
    if (paramId == 1) { damping_.store(v, std::memory_order_release); return true; }
    if (paramId == 2) { width_.store(v, std::memory_order_release); return true; }
    if (paramId == 3) { dryWet_.store(v, std::memory_order_release); return true; }
    return false;
}

double ReverbProcessor::getParameterNormalized(uint32_t paramId) const noexcept {
    if (paramId == 0) return roomSize_.load(std::memory_order_acquire);
    if (paramId == 1) return damping_.load(std::memory_order_acquire);
    if (paramId == 2) return width_.load(std::memory_order_acquire);
    if (paramId == 3) return dryWet_.load(std::memory_order_acquire);
    return 0.0;
}

void ReverbProcessor::process(AudioBuffer& buffer, BufferSize numFrames) noexcept {
    if (isBypassed() || numFrames == 0 || combsL_[0].buf.empty() || buffer.channels() == 0) return;

    const float fb = 0.70f + 0.28f * roomSize_.load(std::memory_order_acquire);
    const float damp1 = damping_.load(std::memory_order_acquire) * 0.4f;
    const float damp2 = 1.0f - damp1;
    const float width = width_.load(std::memory_order_acquire);
    const float wet = dryWet_.load(std::memory_order_acquire);
    const float dry = 1.0f - wet;
    const float wet1 = wet * (width * 0.5f + 0.5f);
    const float wet2 = wet * ((1.0f - width) * 0.5f);

    float* l = buffer.channelData(0);
    float* r = buffer.channels() > 1 ? buffer.channelData(1) : nullptr;

    for (BufferSize i = 0; i < numFrames; ++i) {
        const float inL = l[i];
        const float inR = r ? r[i] : inL;
        const float input = (inL + inR) * 0.015f;

        float outL = 0.0f;
        float outR = 0.0f;
        for (size_t c = 0; c < 8; ++c) {
            outL += combsL_[c].process(input, fb, damp1, damp2);
            outR += combsR_[c].process(input, fb, damp1, damp2);
        }
        for (size_t a = 0; a < 4; ++a) {
            outL = allpassL_[a].process(outL);
            outR = allpassR_[a].process(outR);
        }

        l[i] = inL * dry + outL * wet1 + outR * wet2;
        if (r) r[i] = inR * dry + outR * wet1 + outL * wet2;
    }
}

// ============================================================================
// 7. LimiterProcessor (Lookahead Brickwall Limiter)
// ============================================================================
LimiterProcessor::LimiterProcessor(uint32_t lookaheadSamples)
    : lookaheadSamples_(lookaheadSamples) {}

void LimiterProcessor::prepare(SampleRate sampleRate, BufferSize maxBlock, ChannelCount channels) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    capRing_.assign(static_cast<size_t>(maxBlock) + lookaheadSamples_ + 2, 1.0f);
    lookaheadDelay_.prepare(channels, lookaheadSamples_);
    lookaheadDelay_.setDelaySamples(lookaheadSamples_);
    reset();
}

void LimiterProcessor::reset() noexcept {
    lookaheadDelay_.reset();
    gainSmooth_ = 1.0f;
    std::fill(capRing_.begin(), capRing_.end(), 1.0f);
    absPos_ = 0;
}

void LimiterProcessor::setParameters(float ceilingDb, float driveDb, float releaseMs) noexcept {
    ceilingDb_.store(std::clamp(ceilingDb, -12.0f, 0.0f), std::memory_order_release);
    driveDb_.store(std::clamp(driveDb, 0.0f, 24.0f), std::memory_order_release);
    releaseMs_.store(std::clamp(releaseMs, 10.0f, 500.0f), std::memory_order_release);
}

void LimiterProcessor::applyPreset(const std::string& presetName) noexcept {
    if (presetName == "Transparent -1 dBTP") setParameters(-1.0f, 0.0f, 80.0f);
    else if (presetName == "Loud Master -0.3 dBTP") setParameters(-0.3f, 4.0f, 50.0f);
}

bool LimiterProcessor::setParameterNormalized(uint32_t paramId, double value) noexcept {
    const float v = static_cast<float>(std::clamp(value, 0.0, 1.0));
    if (paramId == 0) { ceilingDb_.store(-12.0f + 12.0f * v, std::memory_order_release); return true; }
    if (paramId == 1) { driveDb_.store(24.0f * v, std::memory_order_release); return true; }
    if (paramId == 2) { releaseMs_.store(10.0f + 490.0f * v, std::memory_order_release); return true; }
    return false;
}

double LimiterProcessor::getParameterNormalized(uint32_t paramId) const noexcept {
    if (paramId == 0) return (ceilingDb_.load(std::memory_order_acquire) + 12.0f) / 12.0f;
    if (paramId == 1) return driveDb_.load(std::memory_order_acquire) / 24.0f;
    if (paramId == 2) return (releaseMs_.load(std::memory_order_acquire) - 10.0f) / 490.0f;
    return 0.0;
}

void LimiterProcessor::process(AudioBuffer& buffer, BufferSize numFrames) noexcept {
    if (isBypassed() || numFrames == 0 || buffer.channels() == 0) return;

    const float ceilingLin = dbToLinear(ceilingDb_.load(std::memory_order_acquire));
    const float driveLin = dbToLinear(driveDb_.load(std::memory_order_acquire));
    const float relCoeff = std::exp(-1.0f / static_cast<float>(sampleRate_ * releaseMs_.load(std::memory_order_acquire) * 0.001));

    // Apply input drive before lookahead delay
    const ChannelCount chCount = std::min<ChannelCount>(2, buffer.channels());
    if (driveLin != 1.0f) {
        for (ChannelCount c = 0; c < chCount; ++c) {
            float* d = buffer.channelData(c);
            for (BufferSize i = 0; i < numFrames; ++i) d[i] *= driveLin;
        }
    }

    float* l = buffer.channelData(0);
    float* r = buffer.channels() > 1 ? buffer.channelData(1) : nullptr;

    // MED-01: true lookahead. Pass 1 computes the gain each INPUT sample needs and back-propagates a
    // linear ramp over the previous `lookaheadSamples_` positions, so the gain reaches the required
    // value exactly when the (delayed) peak sample is output - no hard 0-sample attack.
    const size_t ringSize = capRing_.size();
    const uint32_t L = lookaheadSamples_;
    if (ringSize < static_cast<size_t>(numFrames) + L + 1) return; // not prepared for this block size
    for (BufferSize i = 0; i < numFrames; ++i) {
        const float peak = r ? std::max(std::fabs(l[i]), std::fabs(r[i])) : std::fabs(l[i]);
        const float req = (peak > ceilingLin && peak > 1e-9f) ? (ceilingLin / peak) : 1.0f;
        const uint64_t n = absPos_ + i;
        capRing_[n % ringSize] = req;
        if (req < 1.0f) {
            const uint64_t reach = std::min<uint64_t>(n, L);
            for (uint64_t k = 1; k <= reach; ++k) {
                const float lim = req + (1.0f - req) * static_cast<float>(k) / static_cast<float>(L + 1);
                float& c = capRing_[(n - k) % ringSize];
                if (lim < c) c = lim;
            }
        }
    }

    lookaheadDelay_.process(buffer, numFrames);

    for (BufferSize i = 0; i < numFrames; ++i) {
        const int64_t m = static_cast<int64_t>(absPos_ + i) - static_cast<int64_t>(L);
        const float cap = (m >= 0) ? capRing_[static_cast<uint64_t>(m) % ringSize] : 1.0f;
        if (cap < gainSmooth_) {
            gainSmooth_ = cap;
        } else {
            gainSmooth_ = relCoeff * gainSmooth_ + (1.0f - relCoeff) * cap;
            if (gainSmooth_ > cap) gainSmooth_ = cap;
        }
        l[i] = std::clamp(l[i] * gainSmooth_, -ceilingLin, ceilingLin);
        if (r) r[i] = std::clamp(r[i] * gainSmooth_, -ceilingLin, ceilingLin);
    }
    absPos_ += numFrames;
}

std::vector<std::shared_ptr<IAudioProcessor>> createDefaultJmcSignalFxChain(bool initiallyBypassed) {
    std::vector<std::shared_ptr<IAudioProcessor>> chain;
    chain.reserve(7);
    chain.push_back(std::make_shared<NoiseGateProcessor>());
    chain.push_back(std::make_shared<DeEsserProcessor>());
    chain.push_back(std::make_shared<ParametricEqProcessor>());
    chain.push_back(std::make_shared<CompressorProcessor>());
    chain.push_back(std::make_shared<DelayProcessor>());
    chain.push_back(std::make_shared<ReverbProcessor>());
    chain.push_back(std::make_shared<LimiterProcessor>(64));
    for (auto& fx : chain) {
        fx->setBypassed(initiallyBypassed);
    }
    return chain;
}

} // namespace atlas::dsp
