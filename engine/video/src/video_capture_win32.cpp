#include "atlas/video/video_capture_and_gpu.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mfidl.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <thread>

namespace atlas::video {

namespace {
std::string toLowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

#ifdef _WIN32
std::string wideToUtf8(const wchar_t* wstr) {
    if (!wstr) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}
#endif
} // namespace

std::vector<VideoCaptureDeviceInfo> enumerateVideoCaptureDevices() {
    std::vector<VideoCaptureDeviceInfo> devices;
#ifdef _WIN32
    const bool comOk = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    const bool mfOk = SUCCEEDED(MFStartup(MF_VERSION));

    IMFAttributes* attrs = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 1)) && attrs) {
        if (SUCCEEDED(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                                     MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))) {
            IMFActivate** ppDevices = nullptr;
            UINT32 count = 0;
            if (SUCCEEDED(MFEnumDeviceSources(attrs, &ppDevices, &count))) {
                for (UINT32 i = 0; i < count; ++i) {
                    wchar_t* wName = nullptr;
                    UINT32 nameLen = 0;
                    wchar_t* wSym = nullptr;
                    UINT32 symLen = 0;

                    VideoCaptureDeviceInfo info;
                    if (SUCCEEDED(ppDevices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &wName, &nameLen))) {
                        info.name = wideToUtf8(wName);
                        CoTaskMemFree(wName);
                    }
                    if (SUCCEEDED(ppDevices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &wSym, &symLen))) {
                        info.id = wideToUtf8(wSym);
                        CoTaskMemFree(wSym);
                    }
                    const std::string low = toLowerStr(info.name);
                    info.isVirtualCamera = (low.find("obs") != std::string::npos ||
                                            low.find("virtual") != std::string::npos ||
                                            low.find("scrcpy") != std::string::npos);
                    devices.push_back(std::move(info));
                    ppDevices[i]->Release();
                }
                CoTaskMemFree(ppDevices);
            }
        }
        attrs->Release();
    }

    if (mfOk) MFShutdown();
    if (comOk) CoUninitialize();
#endif
    return devices;
}

HardwareCapabilities detectHardwareCapabilities() {
    HardwareCapabilities caps;
    caps.cpuLogicalCores = std::max<uint32_t>(1u, std::thread::hardware_concurrency());

#ifdef _WIN32
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) {
        caps.totalSystemRamMB = static_cast<uint64_t>(mem.ullTotalPhys / (1024ull * 1024ull));
    }

    IDXGIFactory1* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) && factory) {
        IDXGIAdapter1* adapter = nullptr;
        for (UINT idx = 0; factory->EnumAdapters1(idx, &adapter) != DXGI_ERROR_NOT_FOUND; ++idx) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc))) {
                GpuAdapterInfo g;
                g.name = wideToUtf8(desc.Description);
                g.vendorId = desc.VendorId;
                g.dedicatedVramMB = static_cast<uint64_t>(desc.DedicatedVideoMemory / (1024ull * 1024ull));
                g.supportsNvenc = (desc.VendorId == 0x10DEu);
                g.supportsQsv = (desc.VendorId == 0x8086u);
                g.supportsAmf = (desc.VendorId == 0x1002u);
                caps.gpus.push_back(std::move(g));
            }
            adapter->Release();
        }
        factory->Release();
    }
#else
    const long pages = sysconf(_SC_PHYS_PAGES);
    const long pageSize = sysconf(_SC_PAGE_SIZE);
    if (pages > 0 && pageSize > 0) {
        caps.totalSystemRamMB = static_cast<uint64_t>(pages) * static_cast<uint64_t>(pageSize) / (1024ull * 1024ull);
    }
#endif

    // Prefer NVIDIA NVENC -> Intel QSV -> AMD AMF -> CPU OpenH264 (LGPL/BSD safe)
    for (const auto& g : caps.gpus) {
        if (g.supportsNvenc) { caps.preferredVideoEncoder = "h264_nvenc"; return caps; }
    }
    for (const auto& g : caps.gpus) {
        if (g.supportsQsv) { caps.preferredVideoEncoder = "h264_qsv"; return caps; }
    }
    for (const auto& g : caps.gpus) {
        if (g.supportsAmf) { caps.preferredVideoEncoder = "h264_amf"; return caps; }
    }
    caps.preferredVideoEncoder = "libopenh264";
    return caps;
}

} // namespace atlas::video
