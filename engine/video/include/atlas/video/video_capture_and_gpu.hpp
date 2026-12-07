#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace atlas::video {

struct CameraFormatMode {
    uint32_t width{1280};
    uint32_t height{720};
    double fps{30.0};
    std::string pixelFormat; // "NV12", "YUY2", "MJPG", "RGB32"
};

struct VideoCaptureDeviceInfo {
    std::string id;   // MF symbolic link, "hwnd:<hex>" (window/SCRCPY), or "synthetic:<id>"
    std::string name;
    bool isVirtualCamera{false}; // Detects OBS Virtual Camera, SCRCPY, window capture, etc.
    std::vector<CameraFormatMode> modes;
};

struct GpuAdapterInfo {
    std::string name;
    uint32_t vendorId{0}; // 0x10DE = NVIDIA, 0x8086 = Intel, 0x1002 = AMD
    uint64_t dedicatedVramMB{0};
    bool supportsNvenc{false};
    bool supportsQsv{false};
    bool supportsAmf{false};
    bool supportsD3D11{false};
};

struct HardwareCapabilities {
    uint32_t cpuLogicalCores{1};
    uint64_t totalSystemRamMB{0};
    std::vector<GpuAdapterInfo> gpus;
    std::string preferredVideoEncoder{"libopenh264"}; // Probed actual working encoder
    bool d3d11Available{false};
};

/// Enumerates physical cameras, virtual cameras (OBS Virtual Camera), and optionally visible SCRCPY/app windows.
[[nodiscard]] std::vector<VideoCaptureDeviceInfo> enumerateVideoCaptureDevices(bool includeCaptureWindows = true);

/// Enumerates supported native resolutions/frame rates of a Media Foundation camera (or defaults for window/synthetic).
[[nodiscard]] std::vector<CameraFormatMode> enumerateCameraModes(const std::string& deviceId);

/// Detects real CPU, RAM, GPU (NVIDIA/Intel/AMD), VRAM and actually-probed hardware H.264 encoders.
[[nodiscard]] HardwareCapabilities detectHardwareCapabilities();

} // namespace atlas::video
