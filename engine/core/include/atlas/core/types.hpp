#pragma once

#include <cstdint>

namespace atlas {

using SamplePos = int64_t;
using SampleRate = double;
using BufferSize = uint32_t;
using ChannelCount = uint32_t;

/// Explicit separation of latency contributors (Section 3 requirement:
/// never conflate driver, engine, and plugin latencies or claim "zero latency").
struct LatencyBreakdown {
    uint32_t driverInputSamples{0};
    uint32_t driverOutputSamples{0};
    uint32_t engineBufferSamples{0};
    uint32_t pluginPdcSamples{0};
    SampleRate sampleRate{48000.0};

    [[nodiscard]] uint32_t totalRoundTripSamples() const noexcept {
        return driverInputSamples + driverOutputSamples + engineBufferSamples + pluginPdcSamples;
    }

    [[nodiscard]] double samplesToMs(uint32_t samples) const noexcept {
        return sampleRate > 0.0 ? (static_cast<double>(samples) * 1000.0) / sampleRate : 0.0;
    }

    [[nodiscard]] double driverRoundTripMs() const noexcept {
        return samplesToMs(driverInputSamples + driverOutputSamples);
    }

    [[nodiscard]] double engineMs() const noexcept {
        return samplesToMs(engineBufferSamples);
    }

    [[nodiscard]] double pluginPdcMs() const noexcept {
        return samplesToMs(pluginPdcSamples);
    }

    [[nodiscard]] double totalRoundTripMs() const noexcept {
        return samplesToMs(totalRoundTripSamples());
    }
};

} // namespace atlas
