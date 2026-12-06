#pragma once

#include "atlas/core/types.hpp"
#include "atlas/dsp/audio_buffer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace atlas::core {

struct TimeSignatureChange {
    SamplePos samplePosition{0};
    double bpm{120.0};
    uint32_t numerator{4};
    uint32_t denominator{4};
};

/// Immutable-during-RT tempo & time signature map.
/// Supports meter and BPM changes (e.g. 4/4 -> 3/4 -> 6/8) queried RT-safely.
class TempoMap {
public:
    TempoMap() {
        entries_.push_back(TimeSignatureChange{0, 120.0, 4, 4});
    }

    void setInitial(double bpm, uint32_t num = 4, uint32_t den = 4) {
        entries_.clear();
        entries_.push_back(TimeSignatureChange{0, bpm, num, den});
    }

    void addChange(const TimeSignatureChange& change) {
        entries_.push_back(change);
        std::sort(entries_.begin(), entries_.end(),
                  [](const TimeSignatureChange& a, const TimeSignatureChange& b) {
                      return a.samplePosition < b.samplePosition;
                  });
    }

    [[nodiscard]] const TimeSignatureChange& entryAt(SamplePos pos) const noexcept {
        if (entries_.empty()) {
            static const TimeSignatureChange kDefault{};
            return kDefault;
        }
        size_t idx = 0;
        for (size_t i = 1; i < entries_.size(); ++i) {
            if (entries_[i].samplePosition <= pos) {
                idx = i;
            } else {
                break;
            }
        }
        return entries_[idx];
    }

    [[nodiscard]] double samplesPerBeatAt(SamplePos pos, SampleRate sr) const noexcept {
        const auto& e = entryAt(pos);
        const double quarterSamples = (60.0 / std::max(20.0, e.bpm)) * sr;
        // Beat duration scaled by denominator (4 -> quarter, 8 -> eighth)
        return quarterSamples * (4.0 / static_cast<double>(std::max<uint32_t>(1, e.denominator)));
    }

private:
    std::vector<TimeSignatureChange> entries_;
};

/// Tap Tempo calculator (UI/Control thread safe, zero allocations).
class TapTempo {
public:
    static constexpr size_t kMaxTaps = 8;

    /// Register a tap at timestamp in seconds (monotonic clock).
    /// Returns the estimated BPM (or current BPM if fewer than 2 taps).
    double tap(double timestampSeconds) noexcept {
        if (count_ > 0) {
            const double delta = timestampSeconds - timestamps_[(head_ + kMaxTaps - 1) % kMaxTaps];
            if (delta > resetTimeoutSeconds_ || delta <= 0.05) {
                reset();
            }
        }

        timestamps_[head_] = timestampSeconds;
        head_ = (head_ + 1) % kMaxTaps;
        if (count_ < kMaxTaps) {
            ++count_;
        }

        if (count_ < 2) {
            return currentBpm_;
        }

        // Compute average interval across stored consecutive taps
        const size_t oldest = (head_ + kMaxTaps - count_) % kMaxTaps;
        const size_t newest = (head_ + kMaxTaps - 1) % kMaxTaps;
        const double totalSpan = timestamps_[newest] - timestamps_[oldest];
        const double avgInterval = totalSpan / static_cast<double>(count_ - 1);
        if (avgInterval > 0.0) {
            const double rawBpm = 60.0 / avgInterval;
            currentBpm_ = std::clamp(rawBpm, 30.0, 300.0);
        }
        return currentBpm_;
    }

    void reset() noexcept {
        head_ = 0;
        count_ = 0;
    }

    [[nodiscard]] double bpm() const noexcept { return currentBpm_; }

private:
    std::array<double, kMaxTaps> timestamps_{};
    size_t head_{0};
    size_t count_{0};
    double resetTimeoutSeconds_{2.5};
    double currentBpm_{120.0};
};

/// Sample-accurate RT-safe Metronome with pre-roll count-in and time signature support.
/// Synthesizes accented downbeat (1500 Hz) and upbeat (1000 Hz) clicks with zero allocations.
class Metronome {
public:
    void prepare(SampleRate sampleRate) noexcept {
        sampleRate_ = sampleRate;
        clickDurationSamples_ = static_cast<uint32_t>(0.018 * sampleRate_); // 18 ms crisp click
        reset();
    }

    void reset() noexcept {
        activeClickPos_ = clickDurationSamples_;
        activeClickAccent_ = false;
        countInRemainingSamples_ = 0;
        lastBeatIndex_ = -1;
    }

    void setEnabled(bool enabled) noexcept { enabled_.store(enabled, std::memory_order_release); }
    [[nodiscard]] bool isEnabled() const noexcept { return enabled_.load(std::memory_order_acquire); }

    void setGain(float gain) noexcept { gain_.store(std::clamp(gain, 0.0f, 1.0f), std::memory_order_release); }
    [[nodiscard]] float gain() const noexcept { return gain_.load(std::memory_order_acquire); }

    void setTempoMap(const TempoMap& map) { tempoMap_ = map; }
    [[nodiscard]] const TempoMap& tempoMap() const noexcept { return tempoMap_; }

    /// Start pre-roll count-in for `bars` bars before recording starts at `targetPos`.
    void startCountIn(uint32_t bars, SamplePos targetPos = 0) noexcept {
        const auto& e = tempoMap_.entryAt(targetPos);
        const double spb = tempoMap_.samplesPerBeatAt(targetPos, sampleRate_);
        const double barSamples = spb * static_cast<double>(e.numerator);
        countInRemainingSamples_ = static_cast<SamplePos>(std::llround(barSamples * bars));
        countInTotalSamples_ = countInRemainingSamples_;
        countInBeatLength_ = spb;
        countInNumerator_ = e.numerator;
        lastBeatIndex_ = -1;
    }

    [[nodiscard]] bool isInCountIn() const noexcept { return countInRemainingSamples_ > 0; }
    [[nodiscard]] SamplePos countInRemainingSamples() const noexcept { return countInRemainingSamples_; }

    /// RT-safe: mixes metronome click into `outputBuffer` for `numFrames` starting at `timelinePos`.
    /// If in count-in, advances the count-in countdown and returns the number of frames consumed by count-in.
    BufferSize processRT(SamplePos timelinePos, dsp::AudioBuffer& outputBuffer, BufferSize numFrames) noexcept {
        const bool enabled = enabled_.load(std::memory_order_acquire);
        const float g = gain_.load(std::memory_order_acquire);
        BufferSize countInConsumed = 0;

        constexpr double kTwoPi = 6.28318530717958647692;
        const double accentFreq = 1500.0;
        const double normalFreq = 1000.0;

        for (BufferSize i = 0; i < numFrames; ++i) {
            bool trigger = false;
            bool accent = false;

            if (countInRemainingSamples_ > 0) {
                const SamplePos elapsed = countInTotalSamples_ - countInRemainingSamples_;
                const int64_t beatIdx = static_cast<int64_t>(static_cast<double>(elapsed) / countInBeatLength_);
                if (beatIdx != lastBeatIndex_) {
                    lastBeatIndex_ = beatIdx;
                    trigger = true;
                    accent = (beatIdx % static_cast<int64_t>(std::max<uint32_t>(1, countInNumerator_))) == 0;
                }
                --countInRemainingSamples_;
                ++countInConsumed;
            } else if (enabled) {
                const SamplePos samplePos = timelinePos + static_cast<SamplePos>(i - countInConsumed);
                const auto& entry = tempoMap_.entryAt(samplePos);
                const double spb = tempoMap_.samplesPerBeatAt(samplePos, sampleRate_);
                const SamplePos rel = samplePos - entry.samplePosition;
                const int64_t beatIdx = static_cast<int64_t>(static_cast<double>(rel) / spb);
                const int64_t globalKey = (entry.samplePosition << 16) ^ beatIdx;
                if (globalKey != lastBeatIndex_) {
                    lastBeatIndex_ = globalKey;
                    trigger = true;
                    accent = (beatIdx % static_cast<int64_t>(std::max<uint32_t>(1, entry.numerator))) == 0;
                }
            }

            if (trigger && (enabled || countInConsumed > 0)) {
                activeClickPos_ = 0;
                activeClickAccent_ = accent;
            }

            if (activeClickPos_ < clickDurationSamples_) {
                const double t = static_cast<double>(activeClickPos_) / sampleRate_;
                const double env = std::exp(-t * 180.0);
                const double freq = activeClickAccent_ ? accentFreq : normalFreq;
                const float sample = static_cast<float>(std::sin(kTwoPi * freq * t) * env) * g * (activeClickAccent_ ? 1.0f : 0.65f);
                for (ChannelCount c = 0; c < outputBuffer.channels(); ++c) {
                    outputBuffer.channelData(c)[i] += sample;
                }
                ++activeClickPos_;
            }
        }

        return countInConsumed;
    }

private:
    SampleRate sampleRate_{48000.0};
    TempoMap tempoMap_;
    std::atomic<bool> enabled_{false};
    std::atomic<float> gain_{0.5f};

    uint32_t clickDurationSamples_{864};
    uint32_t activeClickPos_{864};
    bool activeClickAccent_{false};

    SamplePos countInRemainingSamples_{0};
    SamplePos countInTotalSamples_{0};
    double countInBeatLength_{24000.0};
    uint32_t countInNumerator_{4};
    int64_t lastBeatIndex_{-1};
};

} // namespace atlas::core
