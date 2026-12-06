#pragma once

#include "atlas/audio/audio_backend.hpp"

#include <atomic>
#include <memory>
#include <thread>

namespace atlas::audio {

/// Native Windows WASAPI Backend (Shared & Exclusive event-driven).
/// On non-Windows platforms, reports unavailable gracefully.
class WasapiBackend final : public IAudioBackend {
public:
    explicit WasapiBackend(bool exclusiveMode = false);
    ~WasapiBackend() override;

    [[nodiscard]] BackendType type() const noexcept override {
        return exclusiveMode_ ? BackendType::WASAPI_Exclusive : BackendType::WASAPI_Shared;
    }

    [[nodiscard]] std::string backendName() const override {
        return exclusiveMode_ ? "Windows WASAPI (Exclusive)" : "Windows WASAPI (Shared)";
    }

    [[nodiscard]] std::vector<AudioDeviceInfo> enumerateDevices() override;

    bool open(const AudioStreamConfig& config, AudioCallback callback) override;
    bool start() override;
    void stop() override;
    void close() override;

    [[nodiscard]] bool isRunning() const noexcept override { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] LatencyBreakdown latencyBreakdown(uint32_t pluginPdcSamples = 0) const noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool exclusiveMode_{false};
    std::atomic<bool> running_{false};
};

} // namespace atlas::audio
