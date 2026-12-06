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
    BufferSize minBufferSize{32};
    BufferSize maxBufferSize{4096};
    BufferSize preferredBufferSize{128};
    std::vector<SampleRate> supportedSampleRates;
    std::vector<std::string> inputChannelNames;
    std::vector<std::string> outputChannelNames;
    bool isDefault{false};
};

/// Recommended buffer sizes based on physical Behringer UMC1820 validation @ 48 kHz:
/// - 256 samples: recommended initial default (0 XRuns, low latency)
/// - 512 samples: recommended alternative for heavy mixing & plugin chains
/// Manual selection of any driver-supported buffer size remains fully supported.
inline constexpr BufferSize kRecommendedDefaultBufferSize = 256;
inline constexpr BufferSize kRecommendedHeavyMixBufferSize = 512;

struct AudioStreamConfig {
    /// Unified device ID (ASIO / LoopbackSim) or fallback when input/output IDs are empty.
    std::string deviceId;
    /// Optional separate device IDs for full-duplex WASAPI.
    std::string inputDeviceId;
    std::string outputDeviceId;

    SampleRate sampleRate{48000.0};
    BufferSize bufferSize{kRecommendedDefaultBufferSize};

    /// Used when selectedInputChannels / selectedOutputChannels are empty (0..N-1).
    ChannelCount inputChannels{2};
    ChannelCount outputChannels{2};

    /// Independent physical channel selection (0-based hardware channel indices).
    /// Example for Behringer UMC1820: {0, 1, 2, 3} inputs and {0, 1} outputs.
    std::vector<ChannelCount> selectedInputChannels;
    std::vector<ChannelCount> selectedOutputChannels;

    bool exclusiveMode{false};
    void* nativeWindowHandle{nullptr}; // Optional HWND for ASIO init / control panel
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

    /// Optional: opens native driver control panel (supported by ASIO drivers on Windows).
    virtual bool openControlPanel() { return false; }

    /// Optional: returns true if the driver requested a reset (e.g. ASIO buffer/SR change).
    [[nodiscard]] virtual bool hasResetRequest() const noexcept { return false; }

    /// Returns the actual active buffer size and sample rate negotiated with the driver.
    [[nodiscard]] virtual BufferSize actualBufferSize() const noexcept { return 0; }
    [[nodiscard]] virtual SampleRate actualSampleRate() const noexcept { return 0.0; }
};

} // namespace atlas::audio
