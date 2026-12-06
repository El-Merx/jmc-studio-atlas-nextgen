#include "atlas/audio/asio_backend.hpp"

namespace atlas::audio {

AsioBackend::~AsioBackend() {
    close();
}

bool AsioBackend::isSdkEnabled() noexcept {
#if defined(_WIN32) && defined(ATLAS_ENABLE_ASIO)
    return true;
#else
    return false;
#endif
}

std::string AsioBackend::backendName() const {
    if (isSdkEnabled()) {
        return "Steinberg ASIO (Native Windows)";
    }
    return "Steinberg ASIO (SDK not configured — pass -DATLAS_ASIO_SDK_DIR on Windows)";
}

std::vector<AudioDeviceInfo> AsioBackend::enumerateDevices() {
    // Stage 1 Windows hardware integration point:
    // Enumerates HKLM\SOFTWARE\ASIO registry entries via AsioDrivers when ATLAS_ENABLE_ASIO is set.
    return {};
}

bool AsioBackend::open(const AudioStreamConfig& config, AudioCallback /*callback*/) {
    config_ = config;
    return false;
}

bool AsioBackend::start() {
    return false;
}

void AsioBackend::stop() {
    running_.store(false, std::memory_order_release);
}

void AsioBackend::close() {
    stop();
}

LatencyBreakdown AsioBackend::latencyBreakdown(uint32_t pluginPdcSamples) const noexcept {
    LatencyBreakdown b;
    b.driverInputSamples = driverInSamples_;
    b.driverOutputSamples = driverOutSamples_;
    b.engineBufferSamples = config_.bufferSize;
    b.pluginPdcSamples = pluginPdcSamples;
    b.sampleRate = config_.sampleRate;
    return b;
}

} // namespace atlas::audio
