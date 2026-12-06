#pragma once

#include "atlas/audio/audio_backend.hpp"

#include <atomic>

namespace atlas::audio {

/// Steinberg ASIO Backend Adapter (Windows x64).
/// Compiled with full ASIO SDK support when -DATLAS_ASIO_SDK_DIR=<path> is provided.
/// Designed for multichannel hardware interfaces (e.g. Behringer UMC1820 18x20).
class AsioBackend final : public IAudioBackend {
public:
    AsioBackend() = default;
    ~AsioBackend() override;

    [[nodiscard]] BackendType type() const noexcept override { return BackendType::ASIO; }
    [[nodiscard]] std::string backendName() const override;

    [[nodiscard]] static bool isSdkEnabled() noexcept;

    [[nodiscard]] std::vector<AudioDeviceInfo> enumerateDevices() override;

    bool open(const AudioStreamConfig& config, AudioCallback callback) override;
    bool start() override;
    void stop() override;
    void close() override;

    [[nodiscard]] bool isRunning() const noexcept override { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] LatencyBreakdown latencyBreakdown(uint32_t pluginPdcSamples = 0) const noexcept override;

private:
    AudioStreamConfig config_{};
    uint32_t driverInSamples_{0};
    uint32_t driverOutSamples_{0};
    std::atomic<bool> running_{false};
};

} // namespace atlas::audio
