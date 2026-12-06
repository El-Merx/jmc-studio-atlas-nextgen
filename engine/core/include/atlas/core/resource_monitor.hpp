#pragma once

#include <cstdint>

namespace atlas::core {

struct ProcessResourceSnapshot {
    double residentMemoryMB{0.0};
    double peakMemoryMB{0.0};
    double processCpuPercent{0.0};
};

/// Non-RT OS resource monitor (Windows GetProcessMemoryInfo/GetProcessTimes, Linux /proc + getrusage).
/// Must ONLY be called from diagnostic/UI threads, never from the RT audio callback.
class ResourceMonitor {
public:
    ResourceMonitor();
    [[nodiscard]] ProcessResourceSnapshot sample();

private:
    uint64_t lastWallTimeNs_{0};
    uint64_t lastCpuTimeNs_{0};
};

} // namespace atlas::core
