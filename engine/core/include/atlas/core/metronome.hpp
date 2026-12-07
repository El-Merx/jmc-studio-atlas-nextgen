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

/// Tempo & time signature map supporting meter and BPM changes (e.g. 4/4 -> 3/4 -> 6/8).
/// Stores up to kMaxEntries inline (no heap indirection on RT queries) and supports
/// exact tick <-> sample conversion across tempo changes (audit MED-04).
class TempoMap {
public:
    static constexpr size_t kMaxEntries = 64;

    TempoMap() {
        entries_[0] = TimeSignatureChange{0, 120.0, 4, 4};
        count_ = 1;
    }

    void setInitial(double bpm, uint32_t num = 4, uint32_t den = 4) {
        entries_[0] = TimeSignatureChange{0, std::clamp(bpm, 20.0, 300.0),
                                          std::max<uint32_t>(1, num), std::max<uint32_t>(1, den)};
        count_ = 1;
    }

    void clear() noexcept { count_ = 0; }

    void addChange(const TimeSignatureChange& change) {
        TimeSignatureChange clean = change;
        clean.bpm = std::clamp(clean.bpm, 20.0, 300.0);
        clean.numerator = std::max<uint32_t>(1, clean.numerator);
        clean.denominator = std::max<uint32_t>(1, clean.denominator);
        for (size_t i = 0; i < count_; ++i) {
            if (entries_[i].samplePosition == clean.samplePosition) {
                entries_[i] = clean;
                return;
            }
        }
        if (count_ >= kMaxEntries) return;
        entries_[count_++] = clean;
        std::sort(entries_.begin(), entries_.begin() + static_cast<std::ptrdiff_t>(count_),
                  [](const TimeSignatureChange& a, const TimeSignatureChange& b) {
                      return a.samplePosition < b.samplePosition;
                  });
    }

    [[nodiscard]] size_t size() const noexcept { return count_; }
    [[nodiscard]] const TimeSignatureChange& operator[](size_t i) const noexcept { return entries_[i]; }

    [[nodiscard]] const TimeSignatureChange& entryAt(SamplePos pos) const noexcept {
        if (count_ == 0) {
            static const TimeSignatureChange kDefault{};
            return kDefault;
        }
        size_t idx = 0;
        for (size_t i = 1; i < count_; ++i) {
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
        return quarterSamples * (4.0 / static_cast<double>(std::max<uint32_t>(1, e.denominator)));
    }

    /// Converts a MIDI tick offset (relative to timeline 0) to exact SamplePos across tempo changes.
    [[nodiscard]] SamplePos tickToSample(int64_t tick, uint16_t ppq, SampleRate sr) const noexcept {
        if (tick <= 0 || ppq == 0 || sr <= 0.0 || count_ == 0) return 0;
        double accTicks = 0.0;
        for (size_t i = 0; i < count_; ++i) {
            const double bpm = std::max(20.0, entries_[i].bpm);
            const double samplesPerTick = (60.0 / bpm) * sr / static_cast<double>(ppq);
            if (i + 1 < count_) {
                const SamplePos segSamples = std::max<SamplePos>(0, entries_[i + 1].samplePosition - entries_[i].samplePosition);
                const double segTicks = static_cast<double>(segSamples) / samplesPerTick;
                if (static_cast<double>(tick) < accTicks + segTicks) {
                    return entries_[i].samplePosition +
                           static_cast<SamplePos>(std::llround((static_cast<double>(tick) - accTicks) * samplesPerTick));
                }
                accTicks += segTicks;
            } else {
                return entries_[i].samplePosition +
                       static_cast<SamplePos>(std::llround((static_cast<double>(tick) - accTicks) * samplesPerTick));
            }
        }
        return 0;
    }

    /// Converts a SamplePos to musical (bar, beat, subBeatFrac) respecting all meter & tempo changes.
    void sampleToBarBeat(SamplePos pos, SampleRate sr, int& outBar, int& outBeat) const noexcept {
        outBar = 1;
        outBeat = 1;
        if (pos <= 0 || sr <= 0.0 || count_ == 0) return;
        int curBar = 1;
        for (size_t i = 0; i < count_; ++i) {
            const auto& e = entries_[i];
            const SamplePos segStart = e.samplePosition;
            const SamplePos segEnd = (i + 1 < count_) ? entries_[i + 1].samplePosition : pos;
            const double spb = (60.0 / std::max(20.0, e.bpm)) * sr * (4.0 / static_cast<double>(std::max<uint32_t>(1, e.denominator)));
            const double beatsInBar = static_cast<double>(std::max<uint32_t>(1, e.numerator));
            if (pos < segEnd || i + 1 == count_) {
                const double beats = std::max(0.0, static_cast<double>(pos - segStart)) / spb;
                const int wholeBeats = static_cast<int>(std::floor(beats));
                outBar = curBar + (wholeBeats / static_cast<int>(e.numerator));
                outBeat = (wholeBeats % static_cast<int>(e.numerator)) + 1;
                return;
            }
            const double segBeats = std::max(0.0, static_cast<double>(segEnd - segStart)) / spb;
            curBar += static_cast<int>(std::floor(segBeats / beatsInBar));
        }
    }

private:
    std::array<TimeSignatureChange, kMaxEntries> entries_{};
    size_t count_{0};
};

/// Tap Tempo calculator (UI/Control thread safe, zero allocations).
class TapTempo {
public:
    static constexpr size_t kMaxTaps = 8;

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

/// Wait-free single-producer/single-consumer triple buffer (provably data-race-free under C++11 / TSan).
template <typename T>
class TripleBuffer {
public:
    TripleBuffer() = default;
    explicit TripleBuffer(const T& initial) : slots_{initial, initial, initial}, uiCopy_{initial} {}

    /// Producer (UI / control thread) publishes a new snapshot wait-free.
    void publish(const T& value) noexcept {
        uiCopy_ = value;
        slots_[writeIdx_] = value;
        const uint8_t prev = middle_.exchange(static_cast<uint8_t>(writeIdx_ | 0x80u), std::memory_order_acq_rel);
        writeIdx_ = static_cast<uint8_t>(prev & 0x7Fu);
    }

    /// Producer-side read of the last published value (UI thread only).
    [[nodiscard]] const T& uiLatest() const noexcept { return uiCopy_; }

    /// Consumer (RT audio thread) acquires the latest published snapshot wait-free.
    [[nodiscard]] const T& readRT() noexcept {
        if (middle_.load(std::memory_order_relaxed) & 0x80u) {
            const uint8_t prev = middle_.exchange(readIdx_, std::memory_order_acq_rel);
            readIdx_ = static_cast<uint8_t>(prev & 0x7Fu);
        }
        return slots_[readIdx_];
    }

private:
    std::array<T, 3> slots_{};
    T uiCopy_{};
    std::atomic<uint8_t> middle_{1};
    uint8_t writeIdx_{2};
    uint8_t readIdx_{0};
};

/// Sample-accurate RT-safe Metronome with lock-free triple-buffered TempoMap (CRIT-05),
/// pre-roll count-in, time signature support, and configurable physical output pair routing (HIGH-07).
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

    /// Physical stereo output pair offset (0 = Out 1-2, 2 = Out 3-4 Cue, etc.) (HIGH-07).
    void setOutputChannelOffset(ChannelCount offset) noexcept {
        outputChannelOffset_.store(offset, std::memory_order_release);
    }
    [[nodiscard]] ChannelCount outputChannelOffset() const noexcept {
        return outputChannelOffset_.load(std::memory_order_acquire);
    }

    /// Wait-free triple-buffered TempoMap swap (100% TSan-clean — CRIT-05).
    void setTempoMap(const TempoMap& map) noexcept { tempoMapBuf_.publish(map); }
    [[nodiscard]] const TempoMap& tempoMap() const noexcept { return tempoMapBuf_.uiLatest(); }

    /// Start pre-roll count-in for `bars` bars before recording starts at `targetPos`.
    void startCountIn(uint32_t bars, SamplePos targetPos = 0) noexcept {
        const auto& tm = tempoMapBuf_.uiLatest();
        const auto& e = tm.entryAt(targetPos);
        const double spb = tm.samplesPerBeatAt(targetPos, sampleRate_);
        const double barSamples = spb * static_cast<double>(e.numerator);
        countInRemainingSamples_ = static_cast<SamplePos>(std::llround(barSamples * bars));
        countInTotalSamples_ = countInRemainingSamples_;
        countInBeatLength_ = spb;
        countInNumerator_ = e.numerator;
        lastBeatIndex_ = -1;
    }

    [[nodiscard]] bool isInCountIn() const noexcept { return countInRemainingSamples_ > 0; }
    [[nodiscard]] SamplePos countInRemainingSamples() const noexcept { return countInRemainingSamples_; }

    BufferSize processRT(SamplePos timelinePos, dsp::AudioBuffer& outputBuffer, BufferSize numFrames) noexcept {
        const bool enabled = enabled_.load(std::memory_order_acquire);
        const float g = gain_.load(std::memory_order_acquire);
        const auto& tm = tempoMapBuf_.readRT();
        const ChannelCount outCh = outputBuffer.channels();
        ChannelCount pairOff = outputChannelOffset_.load(std::memory_order_acquire);
        if (outCh == 0) return 0;
        if (pairOff >= outCh) pairOff = 0;
        const ChannelCount chL = pairOff;
        const ChannelCount chR = (pairOff + 1 < outCh) ? static_cast<ChannelCount>(pairOff + 1) : pairOff;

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
                const auto& entry = tm.entryAt(samplePos);
                const double spb = tm.samplesPerBeatAt(samplePos, sampleRate_);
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
                outputBuffer.channelData(chL)[i] += sample;
                if (chR != chL) outputBuffer.channelData(chR)[i] += sample;
                ++activeClickPos_;
            }
        }

        return countInConsumed;
    }

private:
    SampleRate sampleRate_{48000.0};
    TripleBuffer<TempoMap> tempoMapBuf_{};
    std::atomic<bool> enabled_{false};
    std::atomic<float> gain_{0.5f};
    std::atomic<ChannelCount> outputChannelOffset_{0};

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
