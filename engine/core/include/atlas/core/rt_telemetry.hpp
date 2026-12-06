#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>

namespace atlas::core {

/// Real-time safe telemetry counters for clipping, XRuns, callback timing percentiles, and DSP load.
/// Strictly zero-alloc and lock-free.
struct RtTelemetry {
    /// Fixed-bucket microsecond histogram (0..9999 us in 10 us buckets + overflow bucket)
    static constexpr size_t kHistogramBuckets = 1024;
    static constexpr uint64_t kBucketWidthUs = 10;

    std::atomic<uint64_t> callbackCount{0};
    std::atomic<uint64_t> xrunCount{0};
    std::atomic<uint64_t> clippingSampleCount{0};
    std::atomic<uint64_t> diskDropSampleCount{0};
    std::atomic<uint64_t> lastCallbackUs{0};
    std::atomic<uint64_t> firstCallbackUs{0};
    std::atomic<uint64_t> minCallbackUs{std::numeric_limits<uint64_t>::max()};
    std::atomic<uint64_t> maxCallbackUs{0};
    std::atomic<uint64_t> maxCallbackIndex{0};
    std::atomic<uint64_t> firstXrunIndex{std::numeric_limits<uint64_t>::max()};
    std::atomic<uint64_t> spikesOver1msCount{0};
    std::atomic<uint64_t> totalCallbackUs{0};
    std::atomic<uint64_t> lastBudgetUs{0};
    std::atomic<float> masterPeakL{0.0f};
    std::atomic<float> masterPeakR{0.0f};
    std::array<std::atomic<uint64_t>, kHistogramBuckets> latencyHistogram{};

    void recordCallbackDuration(uint64_t durationUs, uint64_t budgetUs) noexcept {
        const uint64_t idx = callbackCount.fetch_add(1, std::memory_order_relaxed);
        if (idx == 0) {
            firstCallbackUs.store(durationUs, std::memory_order_relaxed);
        }
        lastCallbackUs.store(durationUs, std::memory_order_relaxed);
        totalCallbackUs.fetch_add(durationUs, std::memory_order_relaxed);
        lastBudgetUs.store(budgetUs, std::memory_order_relaxed);

        uint64_t prevMin = minCallbackUs.load(std::memory_order_relaxed);
        while (durationUs < prevMin &&
               !minCallbackUs.compare_exchange_weak(prevMin, durationUs, std::memory_order_relaxed)) {
        }

        uint64_t prevMax = maxCallbackUs.load(std::memory_order_relaxed);
        while (durationUs > prevMax) {
            if (maxCallbackUs.compare_exchange_weak(prevMax, durationUs, std::memory_order_relaxed)) {
                maxCallbackIndex.store(idx, std::memory_order_relaxed);
                break;
            }
        }

        if (durationUs > 1000) {
            spikesOver1msCount.fetch_add(1, std::memory_order_relaxed);
        }

        const size_t bucket = static_cast<size_t>(durationUs / kBucketWidthUs);
        const size_t clamped = bucket < kHistogramBuckets ? bucket : (kHistogramBuckets - 1);
        latencyHistogram[clamped].fetch_add(1, std::memory_order_relaxed);

        if (budgetUs > 0 && durationUs > budgetUs) {
            if (xrunCount.fetch_add(1, std::memory_order_relaxed) == 0) {
                firstXrunIndex.store(idx, std::memory_order_relaxed);
            }
        }
    }

    void updatePeaks(float peakL, float peakR, uint64_t clippedSamples) noexcept {
        masterPeakL.store(peakL, std::memory_order_relaxed);
        masterPeakR.store(peakR, std::memory_order_relaxed);
        if (clippedSamples > 0) {
            clippingSampleCount.fetch_add(clippedSamples, std::memory_order_relaxed);
        }
    }

    [[nodiscard]] double avgCallbackUs() const noexcept {
        const uint64_t count = callbackCount.load(std::memory_order_relaxed);
        return count > 0 ? static_cast<double>(totalCallbackUs.load(std::memory_order_relaxed)) / static_cast<double>(count)
                         : 0.0;
    }

    [[nodiscard]] double dspLoadPercent() const noexcept {
        const uint64_t budget = lastBudgetUs.load(std::memory_order_relaxed);
        return budget > 0 ? (avgCallbackUs() / static_cast<double>(budget)) * 100.0 : 0.0;
    }

    [[nodiscard]] uint64_t percentileCallbackUs(double percentile) const noexcept {
        const uint64_t total = callbackCount.load(std::memory_order_relaxed);
        if (total == 0) {
            return 0;
        }
        const uint64_t target = static_cast<uint64_t>(static_cast<double>(total) * percentile);
        uint64_t accum = 0;
        for (size_t i = 0; i < kHistogramBuckets; ++i) {
            accum += latencyHistogram[i].load(std::memory_order_relaxed);
            if (accum >= target) {
                return static_cast<uint64_t>(i + 1) * kBucketWidthUs;
            }
        }
        return maxCallbackUs.load(std::memory_order_relaxed);
    }

    void reset() noexcept {
        callbackCount.store(0, std::memory_order_relaxed);
        xrunCount.store(0, std::memory_order_relaxed);
        clippingSampleCount.store(0, std::memory_order_relaxed);
        diskDropSampleCount.store(0, std::memory_order_relaxed);
        lastCallbackUs.store(0, std::memory_order_relaxed);
        firstCallbackUs.store(0, std::memory_order_relaxed);
        minCallbackUs.store(std::numeric_limits<uint64_t>::max(), std::memory_order_relaxed);
        maxCallbackUs.store(0, std::memory_order_relaxed);
        maxCallbackIndex.store(0, std::memory_order_relaxed);
        firstXrunIndex.store(std::numeric_limits<uint64_t>::max(), std::memory_order_relaxed);
        spikesOver1msCount.store(0, std::memory_order_relaxed);
        totalCallbackUs.store(0, std::memory_order_relaxed);
        lastBudgetUs.store(0, std::memory_order_relaxed);
        masterPeakL.store(0.0f, std::memory_order_relaxed);
        masterPeakR.store(0.0f, std::memory_order_relaxed);
        for (auto& b : latencyHistogram) {
            b.store(0, std::memory_order_relaxed);
        }
    }
};

} // namespace atlas::core
