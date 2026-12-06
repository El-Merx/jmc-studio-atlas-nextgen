#include "atlas/core/disk_recorder.hpp"

#include <chrono>

namespace atlas::core {

DiskRecorder::DiskRecorder(size_t ringCapacitySamples)
    : ring_(ringCapacitySamples) {}

DiskRecorder::~DiskRecorder() {
    stop();
}

bool DiskRecorder::start(const std::string& wavPath, uint32_t sampleRate, uint16_t channels) {
    stop();
    if (!writer_.open(wavPath, sampleRate, channels)) {
        return false;
    }
    channels_ = channels;
    ring_.reset();
    droppedSamples_.store(0, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&DiskRecorder::workerLoop, this);
    return true;
}

void DiskRecorder::stop() {
    if (running_.exchange(false, std::memory_order_acq_rel)) {
        if (worker_.joinable()) {
            worker_.join();
        }
        writer_.close();
    }
}

size_t DiskRecorder::pushInterleavedRT(const float* interleavedSamples, size_t sampleCount) noexcept {
    if (!running_.load(std::memory_order_acquire) || interleavedSamples == nullptr || sampleCount == 0) {
        return 0;
    }
    const size_t written = ring_.push(interleavedSamples, sampleCount);
    const size_t dropped = sampleCount - written;
    if (dropped > 0) {
        droppedSamples_.fetch_add(dropped, std::memory_order_relaxed);
    }
    return dropped;
}

void DiskRecorder::workerLoop() {
    constexpr size_t kChunkFrames = 1024;
    std::vector<float> scratch(kChunkFrames * channels_, 0.0f);

    auto drain = [&]() {
        while (true) {
            const size_t avail = ring_.availableToRead();
            const size_t frameAlignedSamples = (avail / channels_) * channels_;
            if (frameAlignedSamples == 0) {
                break;
            }
            const size_t toRead = frameAlignedSamples < scratch.size() ? frameAlignedSamples : scratch.size();
            const size_t got = ring_.pop(scratch.data(), toRead);
            if (got >= channels_) {
                writer_.writeInterleavedFloat(scratch.data(), got / channels_);
            } else {
                break;
            }
        }
    };

    while (running_.load(std::memory_order_acquire)) {
        drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    // Final flush after stop()
    drain();
}

} // namespace atlas::core
