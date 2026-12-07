#include "atlas/audio/loopback_sim_backend.hpp"

#include <algorithm>
#include <chrono>

namespace atlas::audio {

LoopbackSimBackend::LoopbackSimBackend(uint32_t simulatedDriverInSamples,
                                       uint32_t simulatedDriverOutSamples,
                                       bool hardwareLoopbackCable)
    : simDriverInSamples_(simulatedDriverInSamples),
      simDriverOutSamples_(simulatedDriverOutSamples),
      hardwareLoopbackCable_(hardwareLoopbackCable) {}

LoopbackSimBackend::~LoopbackSimBackend() {
    close();
}

namespace {
std::atomic<BufferSize> gSimPreferredBuffer{256};
std::atomic<SampleRate> gSimPreferredSr{0.0};
} // namespace

std::vector<AudioDeviceInfo> LoopbackSimBackend::enumerateDevices() {
    AudioDeviceInfo dev;
    dev.id = "atlas-sim-umc1820-loopback";
    dev.name = "ATLAS Virtual Loopback Interface (18x20 Sim)";
    dev.backend = BackendType::LoopbackSim;
    dev.maxInputChannels = 18;
    dev.maxOutputChannels = 20;
    dev.preferredBufferSize = gSimPreferredBuffer.load(std::memory_order_acquire);
    dev.supportedSampleRates = {44100.0, 48000.0, 88200.0, 96000.0};
    dev.isDefault = true;
    return {dev};
}

void LoopbackSimBackend::triggerSimulatedResetRequest(BufferSize newPreferredBufferSize, SampleRate newSampleRate) noexcept {
    if (newPreferredBufferSize >= 16) {
        gSimPreferredBuffer.store(newPreferredBufferSize, std::memory_order_release);
    }
    if (newSampleRate > 0.0) {
        gSimPreferredSr.store(newSampleRate, std::memory_order_release);
    }
    resetRequested_.store(true, std::memory_order_release);
}

bool LoopbackSimBackend::open(const AudioStreamConfig& config, AudioCallback callback) {
    close();
    resetRequested_.store(false, std::memory_order_release);
    const BufferSize effBuf = config.bufferSize > 0 ? config.bufferSize : gSimPreferredBuffer.load(std::memory_order_acquire);
    const SampleRate overSr = gSimPreferredSr.exchange(0.0, std::memory_order_acq_rel);
    const SampleRate effSr = overSr > 0.0 ? overSr : config.sampleRate;
    if (!callback || effBuf == 0 || effSr <= 0.0) {
        return false;
    }

    config_ = config;
    config_.bufferSize = effBuf;
    config_.sampleRate = effSr;
    callback_ = std::move(callback);

    const ChannelCount inCh = std::max<ChannelCount>(1, config_.inputChannels);
    const ChannelCount outCh = std::max<ChannelCount>(1, config_.outputChannels);
    inputBuf_.allocate(inCh, config_.bufferSize);
    outputBuf_.allocate(outCh, config_.bufferSize);
    inputBuf_.clear(config_.bufferSize);
    outputBuf_.clear(config_.bufferSize);

    const ChannelCount loopCh = std::min(inCh, outCh);
    const uint32_t extraDelay = simDriverInSamples_ + simDriverOutSamples_;
    loopbackDelay_.prepare(loopCh, extraDelay + config_.bufferSize);
    loopbackDelay_.setDelaySamples(extraDelay);

    opened_.store(true, std::memory_order_release);
    return true;
}

bool LoopbackSimBackend::start() {
    if (!opened_.load(std::memory_order_acquire) || running_.load(std::memory_order_acquire)) {
        return false;
    }
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&LoopbackSimBackend::audioThreadMain, this);
    return true;
}

void LoopbackSimBackend::stop() {
    if (running_.exchange(false, std::memory_order_acq_rel)) {
        if (worker_.joinable()) {
            worker_.join();
        }
    }
}

void LoopbackSimBackend::close() {
    stop();
    opened_.store(false, std::memory_order_release);
    callback_ = nullptr;
}

LatencyBreakdown LoopbackSimBackend::latencyBreakdown(uint32_t pluginPdcSamples) const noexcept {
    LatencyBreakdown b;
    b.driverInputSamples = simDriverInSamples_;
    b.driverOutputSamples = simDriverOutSamples_;
    b.engineBufferSamples = config_.bufferSize;
    b.pluginPdcSamples = pluginPdcSamples;
    b.sampleRate = config_.sampleRate;
    return b;
}

void LoopbackSimBackend::pumpOneBlockDeterministic() {
    if (!opened_.load(std::memory_order_acquire) || !callback_) {
        return;
    }

    outputBuf_.clear(config_.bufferSize);
    if (rampInput_.load(std::memory_order_acquire)) {
        inputBuf_.clear(config_.bufferSize);
        const uint64_t base = rampCounter_.load(std::memory_order_relaxed);
        float* ch0 = inputBuf_.channelData(0);
        for (BufferSize i = 0; i < config_.bufferSize; ++i) ch0[i] = static_cast<float>(base + i);
        rampCounter_.store(base + config_.bufferSize, std::memory_order_release);
    }
    callback_(inputBuf_, outputBuf_, config_.bufferSize);

    if (rampInput_.load(std::memory_order_acquire)) {
        // keep ramp input; no loopback cable
    } else if (hardwareLoopbackCable_) {
        const ChannelCount ch = std::min(inputBuf_.channels(), outputBuf_.channels());
        for (ChannelCount c = 0; c < ch; ++c) {
            std::copy_n(outputBuf_.channelData(c), config_.bufferSize, inputBuf_.channelData(c));
        }
        loopbackDelay_.process(inputBuf_, config_.bufferSize);
    } else {
        inputBuf_.clear(config_.bufferSize);
    }
}

void LoopbackSimBackend::audioThreadMain() {
    const auto blockPeriod = std::chrono::duration<double>(
        static_cast<double>(config_.bufferSize) / config_.sampleRate);
    auto nextWake = std::chrono::steady_clock::now();

    while (running_.load(std::memory_order_acquire)) {
        pumpOneBlockDeterministic();
        nextWake += std::chrono::duration_cast<std::chrono::steady_clock::duration>(blockPeriod);
        std::this_thread::sleep_until(nextWake);
    }
}

} // namespace atlas::audio
