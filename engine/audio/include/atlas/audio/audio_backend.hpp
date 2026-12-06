#pragma once

#include "atlas/core/types.hpp"
#include "atlas/dsp/audio_buffer.hpp"

#include <functional>
#include <string>
#include <vector>

namespace atlas::audio {

enum class BackendType {
    LoopbackSim,
    WASAPI_Shared,
    WASAPI_Exclusive,
    ASIO
};

struct AudioDeviceInfo {
    std::string id;
    std::string name;
    BackendType backend{BackendType::LoopbackSim};
    ChannelCount maxInputChannels{0};
    ChannelCount maxOutputChannels{0};
    std::vector<SampleRate> supportedSampleRates;
    bool isDefault{false};
};

struct AudioStreamConfig {
    std::string deviceId;
    SampleRate sampleRate{48000.0};
    BufferSize bufferSize{128};
    ChannelCount inputChannels{2};
    ChannelCount outputChannels{2};
    bool exclusiveMode{false};
};

/// Real-time audio callback invoked by the backend.
/// Must be strictly RT-safe (no allocations, no locks, no disk I/O).
using AudioCallback = std::function<void(const dsp::AudioBuffer& inputs,
                                         dsp::AudioBuffer& outputs,
                                         BufferSize numFrames)>;

class IAudioBackend {
public:
    virtual ~IAudioBackend() = default;

    [[nodiscard]] virtual BackendType type() const noexcept = 0;
    [[nodiscard]] virtual std::string backendName() const = 0;

    [[nodiscard]] virtual std::vector<AudioDeviceInfo> enumerateDevices() = 0;

    virtual bool open(const AudioStreamConfig& config, AudioCallback callback) = 0;
    virtual bool start() = 0;
    virtual void stop() = 0;
    virtual void close() = 0;

    [[nodiscard]] virtual bool isRunning() const noexcept = 0;
    [[nodiscard]] virtual LatencyBreakdown latencyBreakdown(uint32_t pluginPdcSamples = 0) const noexcept = 0;
};

} // namespace atlas::audio
