#include "atlas/core/resource_monitor.hpp"

#include <chrono>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <fstream>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace atlas::core {

namespace {
uint64_t nowWallNs() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

uint64_t currentProcessCpuNs() {
#ifdef _WIN32
    FILETIME createTime{}, exitTime{}, kernelTime{}, userTime{};
    if (GetProcessTimes(GetCurrentProcess(), &createTime, &exitTime, &kernelTime, &userTime)) {
        ULARGE_INTEGER k{}, u{};
        k.LowPart = kernelTime.dwLowDateTime;
        k.HighPart = kernelTime.dwHighDateTime;
        u.LowPart = userTime.dwLowDateTime;
        u.HighPart = userTime.dwHighDateTime;
        return (k.QuadPart + u.QuadPart) * 100ull; // 100-ns ticks -> ns
    }
    return 0;
#else
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        const uint64_t userNs = static_cast<uint64_t>(usage.ru_utime.tv_sec) * 1000000000ull +
                                static_cast<uint64_t>(usage.ru_utime.tv_usec) * 1000ull;
        const uint64_t sysNs = static_cast<uint64_t>(usage.ru_stime.tv_sec) * 1000000000ull +
                               static_cast<uint64_t>(usage.ru_stime.tv_usec) * 1000ull;
        return userNs + sysNs;
    }
    return 0;
#endif
}
} // namespace

ResourceMonitor::ResourceMonitor()
    : lastWallTimeNs_(nowWallNs()), lastCpuTimeNs_(currentProcessCpuNs()) {}

ProcessResourceSnapshot ResourceMonitor::sample() {
    ProcessResourceSnapshot snap{};

#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        snap.residentMemoryMB = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
        snap.peakMemoryMB = static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
    }
#else
    long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) {
        pageSize = 4096;
    }
    std::ifstream statm("/proc/self/statm");
    uint64_t totalPages = 0, rssPages = 0;
    if (statm >> totalPages >> rssPages) {
        snap.residentMemoryMB = static_cast<double>(rssPages * static_cast<uint64_t>(pageSize)) / (1024.0 * 1024.0);
    }
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        // On Linux ru_maxrss is in kilobytes
        snap.peakMemoryMB = static_cast<double>(usage.ru_maxrss) / 1024.0;
    }
#endif

    const uint64_t wallNow = nowWallNs();
    const uint64_t cpuNow = currentProcessCpuNs();
    const uint64_t dWall = wallNow > lastWallTimeNs_ ? (wallNow - lastWallTimeNs_) : 0;
    const uint64_t dCpu = cpuNow > lastCpuTimeNs_ ? (cpuNow - lastCpuTimeNs_) : 0;
    if (dWall > 0) {
        snap.processCpuPercent = (static_cast<double>(dCpu) / static_cast<double>(dWall)) * 100.0;
    }
    lastWallTimeNs_ = wallNow;
    lastCpuTimeNs_ = cpuNow;

    return snap;
}

} // namespace atlas::core
