#include "atlas/video/video_file_decoder.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>

namespace fs = std::filesystem;

namespace atlas::video {

namespace {
FILE* openReadPipe(const std::string& cmd) {
#ifdef _WIN32
    return _popen(cmd.c_str(), "rb");
#else
    return popen(cmd.c_str(), "r");
#endif
}

int closePipe(FILE* p) {
    if (!p) return -1;
#ifdef _WIN32
    return _pclose(p);
#else
    return pclose(p);
#endif
}
} // namespace

std::string resolveBundledToolPath(const std::string& toolName) {
#ifdef _WIN32
    const std::string exeName = toolName + ".exe";
    wchar_t modPath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, modPath, MAX_PATH) > 0) {
        const fs::path exeDir = fs::path(modPath).parent_path();
        const fs::path bundled = exeDir / exeName;
        std::error_code ec;
        if (fs::exists(bundled, ec)) {
            return bundled.string();
        }
        const fs::path bundledSub = exeDir / "ffmpeg" / exeName;
        if (fs::exists(bundledSub, ec)) {
            return bundledSub.string();
        }
    }
    return exeName;
#else
    return toolName;
#endif
}

VideoFileMetadata probeVideoFile(const std::string& filePath, const std::string& ffprobeExe) {
    VideoFileMetadata meta;
    if (filePath.empty()) return meta;
    const std::string probe = ffprobeExe.empty() ? resolveBundledToolPath("ffprobe") : ffprobeExe;

    // Query stream info in compact key=value CSV format
    std::string cmd = "\"" + probe + "\" -v error -show_entries "
                      "stream=codec_type,codec_name,width,height,r_frame_rate:format=duration "
                      "-of default=noprint_wrappers=1 \"" + filePath + "\"";
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";
#endif

    FILE* pipe = openReadPipe(cmd);
    if (!pipe) return meta;

    std::string output;
    char buf[512];
    while (std::fgets(buf, sizeof(buf), pipe) != nullptr) {
        output += buf;
    }
    if (closePipe(pipe) != 0) {
        return meta;
    }

    std::istringstream ss(output);
    std::string line;
    std::string curCodecType;
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);

        if (key == "codec_type") {
            curCodecType = val;
            if (val == "video") meta.hasVideo = true;
            else if (val == "audio") meta.hasAudio = true;
        } else if (key == "codec_name") {
            if (curCodecType == "video" && meta.videoCodec.empty()) meta.videoCodec = val;
            else if (curCodecType == "audio" && meta.audioCodec.empty()) meta.audioCodec = val;
        } else if (key == "width" && curCodecType == "video" && meta.width == 0) {
            meta.width = static_cast<uint32_t>(std::stoul(val));
        } else if (key == "height" && curCodecType == "video" && meta.height == 0) {
            meta.height = static_cast<uint32_t>(std::stoul(val));
        } else if (key == "r_frame_rate" && curCodecType == "video") {
            const auto slash = val.find('/');
            if (slash != std::string::npos) {
                const double num = std::stod(val.substr(0, slash));
                const double den = std::stod(val.substr(slash + 1));
                if (den > 0.0) meta.fps = num / den;
            }
        } else if (key == "duration" && val != "N/A") {
            meta.durationSec = std::stod(val);
        }
    }

    meta.valid = (meta.hasVideo || meta.hasAudio);
    return meta;
}

bool decodeVideoFrameAt(const std::string& filePath,
                        double timestampSec,
                        uint32_t targetW,
                        uint32_t targetH,
                        VideoFrameRGBA& outFrame,
                        const std::string& ffmpegExe) {
    if (filePath.empty() || targetW == 0 || targetH == 0) return false;
    const std::string ff = ffmpegExe.empty() ? resolveBundledToolPath("ffmpeg") : ffmpegExe;

    std::ostringstream cmd;
    cmd << "\"" << ff << "\" -v error -ss " << std::max(0.0, timestampSec)
        << " -i \"" << filePath << "\" -frames:v 1 -vf scale=" << targetW << ":" << targetH
        << " -f rawvideo -pix_fmt rgba -";
    std::string cmdStr = cmd.str();
#ifdef _WIN32
    cmdStr = "\"" + cmdStr + "\"";
#endif

    FILE* pipe = openReadPipe(cmdStr);
    if (!pipe) return false;

    outFrame.allocate(targetW, targetH);
    outFrame.ptsSeconds = timestampSec;
    const size_t expected = outFrame.pixels.size();
    size_t totalRead = 0;
    while (totalRead < expected) {
        const size_t got = std::fread(outFrame.pixels.data() + totalRead, 1, expected - totalRead, pipe);
        if (got == 0) break;
        totalRead += got;
    }
    closePipe(pipe);
    return totalRead == expected;
}

bool generateVideoProxy(const std::string& srcPath,
                        const std::string& proxyOutPath,
                        uint32_t proxyWidth,
                        uint32_t proxyHeight,
                        const std::string& ffmpegExe) {
    if (srcPath.empty() || proxyOutPath.empty()) return false;
    const std::string ff = ffmpegExe.empty() ? resolveBundledToolPath("ffmpeg") : ffmpegExe;

    // Try LGPL-safe encoders (libopenh264 -> mpeg4)
    for (const char* enc : {"libopenh264", "mpeg4"}) {
        std::ostringstream cmd;
        cmd << "\"" << ff << "\" -y -v error -i \"" << srcPath << "\" -vf scale="
            << proxyWidth << ":" << proxyHeight << " -c:v " << enc
            << " -pix_fmt yuv420p -an \"" << proxyOutPath << "\"";
        std::string cmdStr = cmd.str();
#ifdef _WIN32
        cmdStr = "\"" + cmdStr + "\"";
#endif
        if (std::system(cmdStr.c_str()) == 0) {
            return true;
        }
    }
    return false;
}

bool extractAudioToWav(const std::string& videoPath,
                       const std::string& outWavPath,
                       uint32_t sampleRate,
                       const std::string& ffmpegExe) {
    if (videoPath.empty() || outWavPath.empty()) return false;
    const std::string ff = ffmpegExe.empty() ? resolveBundledToolPath("ffmpeg") : ffmpegExe;
    std::ostringstream cmd;
    cmd << "\"" << ff << "\" -y -v error -i \"" << videoPath
        << "\" -vn -acodec pcm_f32le -ac 2 -ar " << sampleRate
        << " \"" << outWavPath << "\"";
    std::string cmdStr = cmd.str();
#ifdef _WIN32
    cmdStr = "\"" + cmdStr + "\"";
#endif
    return std::system(cmdStr.c_str()) == 0;
}

// ============================================================================
// LiveCameraCapture (Windows Media Foundation IMFSourceReader)
// ============================================================================
struct LiveCameraCapture::Impl {
    bool opened{false};
    uint32_t width{0};
    uint32_t height{0};
#ifdef _WIN32
    bool comInit{false};
    bool mfInit{false};
    IMFSourceReader* reader{nullptr};
#endif
};

LiveCameraCapture::LiveCameraCapture() : impl_(std::make_unique<Impl>()) {}
LiveCameraCapture::~LiveCameraCapture() { close(); }

bool LiveCameraCapture::isOpen() const noexcept { return impl_->opened; }

bool LiveCameraCapture::open(const std::string& deviceSymbolicLink, uint32_t targetWidth, uint32_t targetHeight) {
    close();
#ifndef _WIN32
    (void)deviceSymbolicLink;
    (void)targetWidth;
    (void)targetHeight;
    return false;
#else
    impl_->comInit = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    impl_->mfInit = SUCCEEDED(MFStartup(MF_VERSION));
    if (!impl_->mfInit) { close(); return false; }

    IMFAttributes* devAttrs = nullptr;
    if (FAILED(MFCreateAttributes(&devAttrs, 2)) || !devAttrs) { close(); return false; }
    devAttrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (!deviceSymbolicLink.empty()) {
        int wlen = MultiByteToWideChar(CP_UTF8, 0, deviceSymbolicLink.c_str(), -1, nullptr, 0);
        std::wstring wsym(static_cast<size_t>(std::max(0, wlen)), L'\0');
        if (wlen > 0) MultiByteToWideChar(CP_UTF8, 0, deviceSymbolicLink.c_str(), -1, wsym.data(), wlen);
        devAttrs->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, wsym.c_str());
    }

    IMFMediaSource* source = nullptr;
    HRESULT hr = MFCreateDeviceSource(devAttrs, &source);
    devAttrs->Release();
    if (FAILED(hr) || !source) { close(); return false; }

    IMFAttributes* readerAttrs = nullptr;
    MFCreateAttributes(&readerAttrs, 1);
    if (readerAttrs) {
        readerAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }

    hr = MFCreateSourceReaderFromMediaSource(source, readerAttrs, &impl_->reader);
    if (readerAttrs) readerAttrs->Release();
    source->Release();
    if (FAILED(hr) || !impl_->reader) { close(); return false; }

    // Request RGB32 output so MF hardware/video processor handles YUY2/NV12/MJPG conversion
    IMFMediaType* rgbType = nullptr;
    if (SUCCEEDED(MFCreateMediaType(&rgbType)) && rgbType) {
        rgbType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        rgbType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        impl_->reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, rgbType);
        rgbType->Release();
    }

    IMFMediaType* activeType = nullptr;
    if (SUCCEEDED(impl_->reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &activeType)) && activeType) {
        UINT32 w = targetWidth, h = targetHeight;
        MFGetAttributeSize(activeType, MF_MT_FRAME_SIZE, &w, &h);
        impl_->width = w;
        impl_->height = h;
        activeType->Release();
    } else {
        impl_->width = targetWidth;
        impl_->height = targetHeight;
    }

    impl_->opened = true;
    return true;
#endif
}

bool LiveCameraCapture::readFrame(VideoFrameRGBA& outFrame) {
#ifndef _WIN32
    (void)outFrame;
    return false;
#else
    if (!impl_->opened || !impl_->reader) return false;
    DWORD streamIdx = 0, flags = 0;
    LONGLONG ts = 0;
    IMFSample* sample = nullptr;
    if (FAILED(impl_->reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                                         0, &streamIdx, &flags, &ts, &sample)) || !sample) {
        return false;
    }

    IMFMediaBuffer* buf = nullptr;
    bool ok = false;
    if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
        BYTE* data = nullptr;
        DWORD maxLen = 0, curLen = 0;
        if (SUCCEEDED(buf->Lock(&data, &maxLen, &curLen)) && data) {
            outFrame.allocate(impl_->width, impl_->height);
            outFrame.ptsSeconds = static_cast<double>(ts) / 10000000.0;
            const size_t pixels = static_cast<size_t>(impl_->width) * impl_->height;
            if (curLen >= pixels * 4) {
                // Convert BGRA (RGB32) -> RGBA8
                for (size_t i = 0; i < pixels; ++i) {
                    outFrame.pixels[i * 4 + 0] = data[i * 4 + 2];
                    outFrame.pixels[i * 4 + 1] = data[i * 4 + 1];
                    outFrame.pixels[i * 4 + 2] = data[i * 4 + 0];
                    outFrame.pixels[i * 4 + 3] = 255u;
                }
                ok = true;
            }
            buf->Unlock();
        }
        buf->Release();
    }
    sample->Release();
    return ok;
#endif
}

void LiveCameraCapture::close() {
#ifdef _WIN32
    if (impl_->reader) {
        impl_->reader->Release();
        impl_->reader = nullptr;
    }
    if (impl_->mfInit) {
        MFShutdown();
        impl_->mfInit = false;
    }
    if (impl_->comInit) {
        CoUninitialize();
        impl_->comInit = false;
    }
#endif
    impl_->opened = false;
}

} // namespace atlas::video
