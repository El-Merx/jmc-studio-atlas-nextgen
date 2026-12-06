#pragma once

#include "atlas/core/types.hpp"
#include <atomic>

namespace atlas::core {

enum class TransportState : uint32_t {
    Stopped = 0,
    Playing = 1,
    Recording = 2
};

/// Master sample-accurate clock.
/// Single source of truth for audio, MIDI, automation, and video sync.
/// All operations are lock-free and real-time safe.
class SampleClock {
public:
    SampleClock() noexcept = default;

    void configure(SampleRate sr, double bpm = 120.0, uint32_t tsNum = 4, uint32_t tsDen = 4) noexcept {
        sampleRate_.store(sr, std::memory_order_release);
        bpm_.store(bpm, std::memory_order_release);
        timeSigNum_.store(tsNum, std::memory_order_release);
        timeSigDen_.store(tsDen, std::memory_order_release);
    }

    void setPosition(SamplePos pos) noexcept {
        position_.store(pos < 0 ? 0 : pos, std::memory_order_release);
    }

    [[nodiscard]] SamplePos position() const noexcept {
        return position_.load(std::memory_order_acquire);
    }

    /// Called exclusively by the audio RT thread at the end of each block.
    SamplePos advance(BufferSize frames) noexcept {
        return position_.fetch_add(static_cast<SamplePos>(frames), std::memory_order_acq_rel);
    }

    void setTransportState(TransportState state) noexcept {
        state_.store(static_cast<uint32_t>(state), std::memory_order_release);
    }

    [[nodiscard]] TransportState transportState() const noexcept {
        return static_cast<TransportState>(state_.load(std::memory_order_acquire));
    }

    [[nodiscard]] bool isRunning() const noexcept {
        const auto s = transportState();
        return s == TransportState::Playing || s == TransportState::Recording;
    }

    [[nodiscard]] SampleRate sampleRate() const noexcept {
        return sampleRate_.load(std::memory_order_acquire);
    }

    [[nodiscard]] double bpm() const noexcept {
        return bpm_.load(std::memory_order_acquire);
    }

    [[nodiscard]] double positionSeconds() const noexcept {
        const double sr = sampleRate();
        return sr > 0.0 ? static_cast<double>(position()) / sr : 0.0;
    }

    [[nodiscard]] double positionQuarterNotes() const noexcept {
        return positionSeconds() * (bpm() / 60.0);
    }

private:
    std::atomic<SamplePos> position_{0};
    std::atomic<uint32_t> state_{static_cast<uint32_t>(TransportState::Stopped)};
    std::atomic<SampleRate> sampleRate_{48000.0};
    std::atomic<double> bpm_{120.0};
    std::atomic<uint32_t> timeSigNum_{4};
    std::atomic<uint32_t> timeSigDen_{4};
};

} // namespace atlas::core
