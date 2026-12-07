#pragma once

#include <atomic>
#include <cstdint>

namespace atlas::core {

struct ProcessResourceSnapshot {
    double residentMemoryMB{0.0};
    double peakMemoryMB{0.0};
    /// Normalized process CPU usage across all logical cores in [0.0, 100.0].
    double processCpuPercent{0.0};
    /// Raw sum across cores (e.g. 200% = 2 full logical cores).
    double rawMultiCoreCpuPercent{0.0};
    uint32_t logicalCores{1};
    double dedicatedVramUsedMB{0.0};
    double dedicatedVramTotalMB{0.0};
    double diskReadMBps{0.0};
    double diskWriteMBps{0.0};
    double previewFps{0.0};
    uint64_t droppedVideoFrames{0};
};

/// Non-RT OS resource monitor (Windows GetProcessMemoryInfo/GetProcessTimes/GetProcessIoCounters/DXGI,
/// Linux /proc/self/statm + /proc/self/io + getrusage).
/// Must ONLY be called from diagnostic/UI threads, never from the RT audio callback.
class ResourceMonitor {
public:
    ResourceMonitor();
    [[nodiscard]] ProcessResourceSnapshot sample();

    /// Called by UI/viewport each time a preview frame is presented.
    void recordPreviewFrame() noexcept { previewFramesRendered_.fetch_add(1, std::memory_order_relaxed); }
    /// Updates cumulative dropped video frame count observed across active decoders/recorders.
    void setDroppedVideoFrames(uint64_t totalDropped) noexcept {
        droppedVideoFrames_.store(totalDropped, std::memory_order_relaxed);
    }

private:
    uint64_t lastWallTimeNs_{0};
    uint64_t lastCpuTimeNs_{0};
    uint64_t lastReadBytes_{0};
    uint64_t lastWriteBytes_{0};
    uint64_t lastPreviewFrames_{0};
    uint32_t logicalCores_{1};
    std::atomic<uint64_t> previewFramesRendered_{0};
    std::atomic<uint64_t> droppedVideoFrames_{0};
};

} // namespace atlas::core
