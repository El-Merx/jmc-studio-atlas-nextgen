#pragma once

#include "atlas/audio/audio_backend.hpp"

#include <atomic>
#include <memory>
#include <string>

namespace atlas::audio {

/// Native Windows x64 ASIO Backend.
/// Supports full-duplex multichannel capture & playback (e.g. Behringer UMC1820 18x20),
/// independent input/output channel selection, driver control panel, and zero-alloc RT callbacks.
class AsioBackend final : public IAudioBackend {
public:
    AsioBackend();
    ~AsioBackend() override;

    [[nodiscard]] BackendType type() const noexcept override { return BackendType::ASIO; }
    [[nodiscard]] std::string backendName() const override;

    [[nodiscard]] static bool isNativeAsioAvailable() noexcept;

    [[nodiscard]] std::vector<AudioDeviceInfo> enumerateDevices() override;

    bool open(const AudioStreamConfig& config, AudioCallback callback) override;
    bool start() override;
    void stop() override;
    void close() override;

    [[nodiscard]] bool isRunning() const noexcept override { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] LatencyBreakdown latencyBreakdown(uint32_t pluginPdcSamples = 0) const noexcept override;

    bool openControlPanel() override;
    [[nodiscard]] bool hasResetRequest() const noexcept override {
        return resetRequested_.load(std::memory_order_acquire);
    }

    [[nodiscard]] BufferSize actualBufferSize() const noexcept override { return actualBufferSize_; }
    [[nodiscard]] SampleRate actualSampleRate() const noexcept override { return actualSampleRate_; }

    [[nodiscard]] std::string lastError() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> running_{false};
    std::atomic<bool> resetRequested_{false};
    BufferSize actualBufferSize_{0};
    SampleRate actualSampleRate_{0.0};
};

} // namespace atlas::audio
