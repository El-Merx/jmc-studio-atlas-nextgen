#pragma once

#include "atlas/audio/audio_backend.hpp"

#include <atomic>
#include <memory>
#include <string>

namespace atlas::audio {

/// Native Windows WASAPI Full-Duplex Backend (Shared & Exclusive event-driven).
/// Enumerates both capture (input) and render (output) endpoints, supports independent
/// input/output device selection, and bridges capture -> render via a lock-free SPSC ring.
class WasapiBackend final : public IAudioBackend {
public:
    explicit WasapiBackend(bool exclusiveMode = false);
    ~WasapiBackend() override;

    [[nodiscard]] BackendType type() const noexcept override {
        return exclusiveMode_ ? BackendType::WASAPI_Exclusive : BackendType::WASAPI_Shared;
    }

    [[nodiscard]] std::string backendName() const override {
        return exclusiveMode_ ? "Windows WASAPI (Exclusive Full-Duplex)" : "Windows WASAPI (Shared Full-Duplex)";
    }

    [[nodiscard]] std::vector<AudioDeviceInfo> enumerateDevices() override;

    bool open(const AudioStreamConfig& config, AudioCallback callback) override;
    bool start() override;
    void stop() override;
    void close() override;

    [[nodiscard]] bool isRunning() const noexcept override { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] bool hasResetRequest() const noexcept override { return resetRequested_.load(std::memory_order_acquire); }
    [[nodiscard]] LatencyBreakdown latencyBreakdown(uint32_t pluginPdcSamples = 0) const noexcept override;

    [[nodiscard]] BufferSize actualBufferSize() const noexcept override { return actualBufferSize_; }
    [[nodiscard]] SampleRate actualSampleRate() const noexcept override { return actualSampleRate_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool exclusiveMode_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> resetRequested_{false};
    BufferSize actualBufferSize_{0};
    SampleRate actualSampleRate_{0.0};
};

} // namespace atlas::audio
