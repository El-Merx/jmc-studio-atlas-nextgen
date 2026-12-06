#pragma once

#include <atomic>
#include <cstdint>

namespace atlas::core {

/// Real-time safe telemetry counters for clipping, XRuns, and callback timing.
struct RtTelemetry {
    std::atomic<uint64_t> callbackCount{0};
    std::atomic<uint64_t> xrunCount{0};
    std::atomic<uint64_t> clippingSampleCount{0};
    std::atomic<uint64_t> diskDropSampleCount{0};
    std::atomic<uint64_t> lastCallbackUs{0};
    std::atomic<uint64_t> maxCallbackUs{0};
    std::atomic<float> masterPeakL{0.0f};
    std::atomic<float> masterPeakR{0.0f};

    void recordCallbackDuration(uint64_t durationUs, uint64_t budgetUs) noexcept {
        callbackCount.fetch_add(1, std::memory_order_relaxed);
        lastCallbackUs.store(durationUs, std::memory_order_relaxed);

        uint64_t prevMax = maxCallbackUs.load(std::memory_order_relaxed);
        while (durationUs > prevMax &&
               !maxCallbackUs.compare_exchange_weak(prevMax, durationUs, std::memory_order_relaxed)) {
        }

        if (budgetUs > 0 && durationUs > budgetUs) {
            xrunCount.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void updatePeaks(float peakL, float peakR, uint64_t clippedSamples) noexcept {
        masterPeakL.store(peakL, std::memory_order_relaxed);
        masterPeakR.store(peakR, std::memory_order_relaxed);
        if (clippedSamples > 0) {
            clippingSampleCount.fetch_add(clippedSamples, std::memory_order_relaxed);
        }
    }

    void reset() noexcept {
        callbackCount.store(0, std::memory_order_relaxed);
        xrunCount.store(0, std::memory_order_relaxed);
        clippingSampleCount.store(0, std::memory_order_relaxed);
        diskDropSampleCount.store(0, std::memory_order_relaxed);
        lastCallbackUs.store(0, std::memory_order_relaxed);
        maxCallbackUs.store(0, std::memory_order_relaxed);
        masterPeakL.store(0.0f, std::memory_order_relaxed);
        masterPeakR.store(0.0f, std::memory_order_relaxed);
    }
};

} // namespace atlas::core
