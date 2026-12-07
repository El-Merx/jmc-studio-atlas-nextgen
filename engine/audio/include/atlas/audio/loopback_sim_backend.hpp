#pragma once

#include "atlas/audio/audio_backend.hpp"
#include "atlas/dsp/delay_line.hpp"

#include <atomic>
#include <thread>

namespace atlas::audio {

/// Portable loopback simulation backend.
/// Simulates a hardware audio interface with configurable driver input/output latency
/// and a physical loopback cable (Output -> Delayed Input), usable in both
/// stepped deterministic mode (for CI tests) and timed real-time thread mode.
class LoopbackSimBackend final : public IAudioBackend {
public:
    LoopbackSimBackend(uint32_t simulatedDriverInSamples = 64,
                       uint32_t simulatedDriverOutSamples = 64,
                       bool hardwareLoopbackCable = true);
    ~LoopbackSimBackend() override;

    [[nodiscard]] BackendType type() const noexcept override { return BackendType::LoopbackSim; }
    [[nodiscard]] std::string backendName() const override { return "LoopbackSim (Portable Verification)"; }

    [[nodiscard]] std::vector<AudioDeviceInfo> enumerateDevices() override;

    bool open(const AudioStreamConfig& config, AudioCallback callback) override;
    bool start() override;
    void stop() override;
    void close() override;

    [[nodiscard]] bool isRunning() const noexcept override { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] bool hasResetRequest() const noexcept override { return resetRequested_.load(std::memory_order_acquire); }
    [[nodiscard]] LatencyBreakdown latencyBreakdown(uint32_t pluginPdcSamples = 0) const noexcept override;
    [[nodiscard]] BufferSize actualBufferSize() const noexcept override { return config_.bufferSize; }
    [[nodiscard]] SampleRate actualSampleRate() const noexcept override { return config_.sampleRate; }

    /// Deterministic single-block pump (for automated tests without wall-clock jitter).
    void pumpOneBlockDeterministic();

    /// Simulates an ASIO kAsioResetRequest / buffer-size change from the driver control panel.
    void triggerSimulatedResetRequest(BufferSize newPreferredBufferSize = 512, SampleRate newSampleRate = 0.0) noexcept;

    /// Test hook: drives input channel 0 with a monotonically increasing integer ramp (frame counter)
    /// instead of silence/loopback, so tests can prove sample-exact contiguity of recorded audio.
    void enableRampInput(bool on) noexcept { rampInput_.store(on, std::memory_order_release); }
    [[nodiscard]] uint64_t rampFrameCounter() const noexcept { return rampCounter_.load(std::memory_order_acquire); }

private:
    void audioThreadMain();

    uint32_t simDriverInSamples_{64};
    uint32_t simDriverOutSamples_{64};
    bool hardwareLoopbackCable_{true};

    AudioStreamConfig config_{};
    AudioCallback callback_;
    dsp::AudioBuffer inputBuf_;
    dsp::AudioBuffer outputBuf_;
    dsp::DelayLine loopbackDelay_;

    std::atomic<bool> rampInput_{false};
    std::atomic<uint64_t> rampCounter_{0};
    std::atomic<bool> opened_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> resetRequested_{false};
    std::thread worker_;
};

} // namespace atlas::audio
