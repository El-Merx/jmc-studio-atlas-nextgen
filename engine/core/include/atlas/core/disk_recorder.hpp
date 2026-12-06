#pragma once

#include "atlas/core/spsc_ring_buffer.hpp"
#include "atlas/core/wav_writer.hpp"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace atlas::core {

/// Lock-free non-destructive disk recorder.
/// Audio RT thread calls pushInterleavedRT() (zero locks, zero allocs).
/// Background worker thread drains the SPSC ring buffer to disk.
class DiskRecorder {
public:
    explicit DiskRecorder(size_t ringCapacitySamples = 48000 * 4 * 2);
    ~DiskRecorder();

    DiskRecorder(const DiskRecorder&) = delete;
    DiskRecorder& operator=(const DiskRecorder&) = delete;

    bool start(const std::string& wavPath, uint32_t sampleRate, uint16_t channels);
    void stop();

    /// RT-safe: called ONLY from the audio callback thread.
    /// Returns number of dropped samples (0 on healthy operation).
    size_t pushInterleavedRT(const float* interleavedSamples, size_t sampleCount) noexcept;

    [[nodiscard]] bool isRecording() const noexcept {
        return running_.load(std::memory_order_acquire);
    }

    [[nodiscard]] uint64_t droppedSamples() const noexcept {
        return droppedSamples_.load(std::memory_order_acquire);
    }

    [[nodiscard]] uint64_t framesWritten() const noexcept {
        return writer_.framesWritten();
    }

private:
    void workerLoop();

    SpscRingBuffer<float> ring_;
    WavWriter writer_;
    uint16_t channels_{2};
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> droppedSamples_{0};
    std::thread worker_;
};

} // namespace atlas::core
