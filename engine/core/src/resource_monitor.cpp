#include "atlas/core/resource_monitor.hpp"

#include <algorithm>
#include <chrono>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include <dxgi1_4.h>
#else
#include <fstream>
#include <string>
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

void currentProcessDiskIo(uint64_t& outReadBytes, uint64_t& outWriteBytes) {
    outReadBytes = 0;
    outWriteBytes = 0;
#ifdef _WIN32
    IO_COUNTERS io{};
    if (GetProcessIoCounters(GetCurrentProcess(), &io)) {
        outReadBytes = static_cast<uint64_t>(io.ReadTransferCount);
        outWriteBytes = static_cast<uint64_t>(io.WriteTransferCount);
    }
#else
    std::ifstream f("/proc/self/io");
    std::string key;
    uint64_t val = 0;
    while (f >> key >> val) {
        if (key == "read_bytes:") outReadBytes = val;
        else if (key == "write_bytes:") outWriteBytes = val;
    }
#endif
}

void queryDxgiVram(double& outUsedMB, double& outTotalMB) {
    outUsedMB = 0.0;
    outTotalMB = 0.0;
#ifdef _WIN32
    IDXGIFactory4* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory))) && factory) {
        IDXGIAdapter1* adapter1 = nullptr;
        for (UINT idx = 0; factory->EnumAdapters1(idx, &adapter1) != DXGI_ERROR_NOT_FOUND; ++idx) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter1->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
                const double total = static_cast<double>(desc.DedicatedVideoMemory) / (1024.0 * 1024.0);
                if (total > outTotalMB) {
                    outTotalMB = total;
                    IDXGIAdapter3* adapter3 = nullptr;
                    if (SUCCEEDED(adapter1->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3))) && adapter3) {
                        DXGI_QUERY_VIDEO_MEMORY_INFO memInfo{};
                        if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memInfo))) {
                            outUsedMB = static_cast<double>(memInfo.CurrentUsage) / (1024.0 * 1024.0);
                        }
                        adapter3->Release();
                    }
                }
            }
            adapter1->Release();
        }
        factory->Release();
    }
#endif
}
} // namespace

ResourceMonitor::ResourceMonitor()
    : lastWallTimeNs_(nowWallNs()),
      lastCpuTimeNs_(currentProcessCpuNs()),
      logicalCores_(std::max<uint32_t>(1u, std::thread::hardware_concurrency())) {
    currentProcessDiskIo(lastReadBytes_, lastWriteBytes_);
}

ProcessResourceSnapshot ResourceMonitor::sample() {
    ProcessResourceSnapshot snap{};
    snap.logicalCores = logicalCores_;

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
        snap.peakMemoryMB = static_cast<double>(usage.ru_maxrss) / 1024.0;
    }
#endif

    queryDxgiVram(snap.dedicatedVramUsedMB, snap.dedicatedVramTotalMB);

    const uint64_t wallNow = nowWallNs();
    const uint64_t cpuNow = currentProcessCpuNs();
    uint64_t readNow = 0, writeNow = 0;
    currentProcessDiskIo(readNow, writeNow);
    const uint64_t framesNow = previewFramesRendered_.load(std::memory_order_relaxed);
    snap.droppedVideoFrames = droppedVideoFrames_.load(std::memory_order_relaxed);

    const uint64_t dWall = wallNow > lastWallTimeNs_ ? (wallNow - lastWallTimeNs_) : 0;
    const uint64_t dCpu = cpuNow > lastCpuTimeNs_ ? (cpuNow - lastCpuTimeNs_) : 0;
    if (dWall > 0) {
        const double dtSec = static_cast<double>(dWall) * 1e-9;
        snap.rawMultiCoreCpuPercent = (static_cast<double>(dCpu) / static_cast<double>(dWall)) * 100.0;
        snap.processCpuPercent = std::clamp(
            snap.rawMultiCoreCpuPercent / static_cast<double>(logicalCores_), 0.0, 100.0);
        if (dtSec > 1e-6) {
            const uint64_t dRead = readNow >= lastReadBytes_ ? (readNow - lastReadBytes_) : 0;
            const uint64_t dWrite = writeNow >= lastWriteBytes_ ? (writeNow - lastWriteBytes_) : 0;
            const uint64_t dFrames = framesNow >= lastPreviewFrames_ ? (framesNow - lastPreviewFrames_) : 0;
            snap.diskReadMBps = (static_cast<double>(dRead) / (1024.0 * 1024.0)) / dtSec;
            snap.diskWriteMBps = (static_cast<double>(dWrite) / (1024.0 * 1024.0)) / dtSec;
            snap.previewFps = static_cast<double>(dFrames) / dtSec;
        }
    }
    lastWallTimeNs_ = wallNow;
    lastCpuTimeNs_ = cpuNow;
    lastReadBytes_ = readNow;
    lastWriteBytes_ = writeNow;
    lastPreviewFrames_ = framesNow;

    return snap;
}

} // namespace atlas::core
