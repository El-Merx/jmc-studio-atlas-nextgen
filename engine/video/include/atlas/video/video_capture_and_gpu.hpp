#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace atlas::video {

struct VideoCaptureDeviceInfo {
    std::string id;
    std::string name;
    bool isVirtualCamera{false}; // Detects OBS Virtual Camera, SCRCPY, etc.
};

struct GpuAdapterInfo {
    std::string name;
    uint32_t vendorId{0}; // 0x10DE = NVIDIA, 0x8086 = Intel, 0x1002 = AMD
    uint64_t dedicatedVramMB{0};
    bool supportsNvenc{false};
    bool supportsQsv{false};
    bool supportsAmf{false};
};

struct HardwareCapabilities {
    uint32_t cpuLogicalCores{1};
    uint64_t totalSystemRamMB{0};
    std::vector<GpuAdapterInfo> gpus;
    std::string preferredVideoEncoder{"libopenh264"}; // h264_nvenc | h264_qsv | h264_amf | libopenh264
};

/// Enumerates physical cameras and virtual cameras (OBS Virtual Camera, SCRCPY) via Windows Media Foundation.
[[nodiscard]] std::vector<VideoCaptureDeviceInfo> enumerateVideoCaptureDevices();

/// Detects real CPU, RAM, GPU (NVIDIA/Intel/AMD) and VRAM capabilities via DXGI on Windows (or OS APIs on Linux).
[[nodiscard]] HardwareCapabilities detectHardwareCapabilities();

} // namespace atlas::video
