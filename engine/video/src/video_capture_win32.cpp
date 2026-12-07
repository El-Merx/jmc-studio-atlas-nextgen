#include "atlas/video/video_capture_and_gpu.hpp"

#include "atlas/video/av_mp4_writer.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>

namespace atlas::video {

namespace {
#ifdef _WIN32
std::string toLowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string wideToUtf8(const wchar_t* wstr) {
    if (!wstr) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (wlen <= 1) return {};
    std::wstring out(static_cast<size_t>(wlen - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), wlen);
    return out;
}

std::string subtypeName(const GUID& sub) {
    if (IsEqualGUID(sub, MFVideoFormat_NV12)) return "NV12";
    if (IsEqualGUID(sub, MFVideoFormat_YUY2)) return "YUY2";
    if (IsEqualGUID(sub, MFVideoFormat_MJPG)) return "MJPG";
    if (IsEqualGUID(sub, MFVideoFormat_RGB32)) return "RGB32";
    if (IsEqualGUID(sub, MFVideoFormat_ARGB32)) return "ARGB32";
    if (IsEqualGUID(sub, MFVideoFormat_I420)) return "I420";
    return "NATIVE";
}

BOOL CALLBACK enumWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* out = reinterpret_cast<std::vector<VideoCaptureDeviceInfo>*>(lParam);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    wchar_t title[256]{};
    const int len = GetWindowTextW(hwnd, title, 255);
    if (len <= 0) return TRUE;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc) || (rc.right - rc.left) < 120 || (rc.bottom - rc.top) < 90) return TRUE;

    const std::string utfTitle = wideToUtf8(title);
    const std::string low = toLowerStr(utfTitle);
    // Prioritize SCRCPY / mobile mirror / camera windows, while also allowing general window capture
    const bool isScrcpy = (low.find("scrcpy") != std::string::npos);
    if (!isScrcpy && low.find("jmc studio atlas") != std::string::npos) return TRUE;

    char idBuf[64]{};
    std::snprintf(idBuf, sizeof(idBuf), "hwnd:%llx",
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(hwnd)));
    VideoCaptureDeviceInfo dev;
    dev.id = idBuf;
    dev.name = (isScrcpy ? "[SCRCPY Window] " : "[Ventana] ") + utfTitle;
    dev.isVirtualCamera = true;
    dev.modes.push_back({static_cast<uint32_t>((rc.right - rc.left) & ~1),
                         static_cast<uint32_t>((rc.bottom - rc.top) & ~1), 30.0, "RGB32"});
    if (isScrcpy) out->insert(out->begin(), std::move(dev));
    else if (out->size() < 24) out->push_back(std::move(dev));
    return TRUE;
}
#endif
} // namespace

std::vector<CameraFormatMode> enumerateCameraModes(const std::string& deviceId) {
    std::vector<CameraFormatMode> modes;
    if (deviceId.rfind("synthetic:", 0) == 0 || deviceId.rfind("hwnd:", 0) == 0) {
        modes = {{1920, 1080, 30.0, "RGB32"}, {1280, 720, 30.0, "RGB32"},
                 {1280, 720, 60.0, "RGB32"}, {640, 360, 30.0, "RGB32"}};
        return modes;
    }
#ifdef _WIN32
    if (deviceId.empty()) return {{1280, 720, 30.0, "NV12"}, {640, 360, 30.0, "NV12"}};
    const bool comOk = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    const bool mfOk = SUCCEEDED(MFStartup(MF_VERSION));
    if (mfOk) {
        IMFAttributes* devAttrs = nullptr;
        if (SUCCEEDED(MFCreateAttributes(&devAttrs, 2)) && devAttrs) {
            devAttrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
            const std::wstring wsym = utf8ToWide(deviceId);
            devAttrs->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, wsym.c_str());
            IMFMediaSource* source = nullptr;
            if (SUCCEEDED(MFCreateDeviceSource(devAttrs, &source)) && source) {
                IMFSourceReader* reader = nullptr;
                if (SUCCEEDED(MFCreateSourceReaderFromMediaSource(source, nullptr, &reader)) && reader) {
                    for (DWORD idx = 0; idx < 128; ++idx) {
                        IMFMediaType* mt = nullptr;
                        const HRESULT hr = reader->GetNativeMediaType(
                            static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), idx, &mt);
                        if (hr == MF_E_NO_MORE_TYPES || FAILED(hr) || !mt) break;
                        UINT32 w = 0, h = 0, num = 30, den = 1;
                        GUID sub{};
                        MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &w, &h);
                        MFGetAttributeRatio(mt, MF_MT_FRAME_RATE, &num, &den);
                        mt->GetGUID(MF_MT_SUBTYPE, &sub);
                        mt->Release();
                        if (w >= 160 && h >= 90) {
                            const double fps = (den > 0) ? (static_cast<double>(num) / static_cast<double>(den)) : 30.0;
                            const bool dup = std::any_of(modes.begin(), modes.end(), [&](const CameraFormatMode& m) {
                                return m.width == w && m.height == h && std::fabs(m.fps - fps) < 0.5;
                            });
                            if (!dup) {
                                modes.push_back({w, h, std::round(fps * 100.0) / 100.0, subtypeName(sub)});
                            }
                        }
                    }
                    reader->Release();
                }
                source->Release();
            }
            devAttrs->Release();
        }
        MFShutdown();
    }
    if (comOk) CoUninitialize();
#endif
    if (modes.empty()) {
        modes = {{1920, 1080, 30.0, "NV12"}, {1280, 720, 30.0, "NV12"}, {640, 360, 30.0, "NV12"}};
    } else {
        std::sort(modes.begin(), modes.end(), [](const CameraFormatMode& a, const CameraFormatMode& b) {
            const uint64_t pa = static_cast<uint64_t>(a.width) * a.height;
            const uint64_t pb = static_cast<uint64_t>(b.width) * b.height;
            if (pa != pb) return pa > pb;
            return a.fps > b.fps;
        });
    }
    return modes;
}

std::vector<VideoCaptureDeviceInfo> enumerateVideoCaptureDevices(bool includeCaptureWindows) {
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
                    ppDevices[i]->Release();
                    info.modes = enumerateCameraModes(info.id);
                    devices.push_back(std::move(info));
                }
                CoTaskMemFree(ppDevices);
            }
        }
        attrs->Release();
    }

    if (includeCaptureWindows) {
        std::vector<VideoCaptureDeviceInfo> winDevs;
        EnumWindows(enumWindowsProc, reinterpret_cast<LPARAM>(&winDevs));
        for (auto& w : winDevs) devices.push_back(std::move(w));
    }

    if (mfOk) MFShutdown();
    if (comOk) CoUninitialize();
#else
    (void)includeCaptureWindows;
#endif
    return devices;
}

HardwareCapabilities detectHardwareCapabilities() {
    static std::once_flag sOnce;
    static HardwareCapabilities sCached;
    std::call_once(sOnce, [] {
        HardwareCapabilities caps;
        caps.cpuLogicalCores = std::max<uint32_t>(1u, std::thread::hardware_concurrency());

        // Probe real encoder availability (prevents false positives on GPUs without NVENC such as GT 1030).
        const bool nvencOk = probeVideoEncoder("h264_nvenc", 640, 360, 30);
        const bool qsvOk = probeVideoEncoder("h264_qsv", 640, 360, 30);
        const bool amfOk = probeVideoEncoder("h264_amf", 640, 360, 30);

#ifdef _WIN32
        MEMORYSTATUSEX mem{};
        mem.dwLength = sizeof(mem);
        if (GlobalMemoryStatusEx(&mem)) {
            caps.totalSystemRamMB = static_cast<uint64_t>(mem.ullTotalPhys / (1024ull * 1024ull));
        }

        ID3D11Device* d3dDev = nullptr;
        ID3D11DeviceContext* d3dCtx = nullptr;
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                        nullptr, 0, D3D11_SDK_VERSION, &d3dDev, &fl, &d3dCtx))) {
            caps.d3d11Available = true;
            if (d3dCtx) d3dCtx->Release();
            if (d3dDev) d3dDev->Release();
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
                    g.supportsNvenc = (desc.VendorId == 0x10DEu) && nvencOk;
                    g.supportsQsv = (desc.VendorId == 0x8086u) && qsvOk;
                    g.supportsAmf = (desc.VendorId == 0x1002u) && amfOk;
                    g.supportsD3D11 = caps.d3d11Available && ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0);
                    caps.gpus.push_back(std::move(g));
                }
                adapter->Release();
            }
            factory->Release();
        }
#else
        (void)nvencOk;
        (void)qsvOk;
        (void)amfOk;
        const long pages = sysconf(_SC_PHYS_PAGES);
        const long pageSize = sysconf(_SC_PAGE_SIZE);
        if (pages > 0 && pageSize > 0) {
            caps.totalSystemRamMB = static_cast<uint64_t>(pages) * static_cast<uint64_t>(pageSize) / (1024ull * 1024ull);
        }
#endif

        caps.preferredVideoEncoder.clear();
        for (const auto& candidate : h264EncoderChain()) {
            if (probeVideoEncoder(candidate, 640, 360, 30)) {
                caps.preferredVideoEncoder = candidate;
                break;
            }
        }
        if (caps.preferredVideoEncoder.empty()) {
            caps.preferredVideoEncoder = "libopenh264";
        }
        sCached = std::move(caps);
    });
    return sCached;
}

} // namespace atlas::video
