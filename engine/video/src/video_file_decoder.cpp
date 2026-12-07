#include "atlas/video/video_file_decoder.hpp"

#include "atlas/core/wav_writer.hpp"
#include "atlas/video/av_mp4_writer.hpp"
#include "atlas/video/persistent_video_decoder.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

namespace fs = std::filesystem;

namespace atlas::video {

std::string resolveBundledToolPath(const std::string& toolName) {
    // Kept only for developer/test tooling. The application itself no longer spawns any
    // multimedia executable: probing, decoding, proxies and export all run in-process via libav.
#ifdef _WIN32
    const std::string exeName = toolName + ".exe";
    wchar_t modPath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, modPath, MAX_PATH) > 0) {
        const fs::path exeDir = fs::path(modPath).parent_path();
        std::error_code ec;
        if (fs::exists(exeDir / exeName, ec)) return (exeDir / exeName).string();
        if (fs::exists(exeDir / "ffmpeg" / exeName, ec)) return (exeDir / "ffmpeg" / exeName).string();
    }
    return exeName;
#else
    return toolName;
#endif
}

VideoFileMetadata probeVideoFile(const std::string& filePath, const std::string&) {
    VideoFileMetadata meta;
    if (filePath.empty()) return meta;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, filePath.c_str(), nullptr, nullptr) < 0) return meta;
    if (avformat_find_stream_info(fmt, nullptr) >= 0) {
        for (unsigned i = 0; i < fmt->nb_streams; ++i) {
            const AVCodecParameters* cp = fmt->streams[i]->codecpar;
            const AVCodecDescriptor* desc = avcodec_descriptor_get(cp->codec_id);
            const char* name = desc ? desc->name : "";
            if (cp->codec_type == AVMEDIA_TYPE_VIDEO && !meta.hasVideo) {
                meta.hasVideo = true;
                meta.width = static_cast<uint32_t>(cp->width);
                meta.height = static_cast<uint32_t>(cp->height);
                meta.videoCodec = name;
                const AVRational fr = av_guess_frame_rate(fmt, fmt->streams[i], nullptr);
                if (fr.num > 0 && fr.den > 0) meta.fps = av_q2d(fr);
            } else if (cp->codec_type == AVMEDIA_TYPE_AUDIO && !meta.hasAudio) {
                meta.hasAudio = true;
                meta.audioCodec = name;
            }
        }
        if (fmt->duration > 0) meta.durationSec = static_cast<double>(fmt->duration) / AV_TIME_BASE;
    }
    avformat_close_input(&fmt);
    meta.valid = (meta.hasVideo || meta.hasAudio);
    return meta;
}

namespace {
// Process-wide pool of persistent decoders so legacy one-shot callers never re-open a file per frame.
struct PoolEntry {
    std::string path;
    uint32_t w{0}, h{0};
    std::unique_ptr<PersistentVideoDecoder> dec;
};
std::mutex gPoolMu;
std::list<PoolEntry> gPool;
constexpr size_t kPoolMax = 16;
} // namespace

bool decodeVideoFrameAt(const std::string& filePath, double timestampSec, uint32_t targetW, uint32_t targetH,
                        VideoFrameRGBA& outFrame, const std::string&) {
    if (filePath.empty() || targetW == 0 || targetH == 0) return false;
    std::unique_lock<std::mutex> lk(gPoolMu);
    for (auto it = gPool.begin(); it != gPool.end(); ++it) {
        if (it->path == filePath && it->w == targetW && it->h == targetH) {
            gPool.splice(gPool.begin(), gPool, it);
            return gPool.front().dec->decodeAt(timestampSec, outFrame);
        }
    }
    auto dec = std::make_unique<PersistentVideoDecoder>();
    if (!dec->open(filePath, targetW, targetH, false)) return false;
    gPool.push_front(PoolEntry{filePath, targetW, targetH, std::move(dec)});
    while (gPool.size() > kPoolMax) gPool.pop_back();
    return gPool.front().dec->decodeAt(timestampSec, outFrame);
}

bool generateVideoProxy(const std::string& srcPath, const std::string& proxyOutPath, uint32_t proxyWidth,
                        uint32_t proxyHeight, const std::string&) {
    if (srcPath.empty() || proxyOutPath.empty()) return false;
    const VideoFileMetadata meta = probeVideoFile(srcPath);
    if (!meta.hasVideo) return false;
    PersistentVideoDecoder dec;
    proxyWidth &= ~1u;
    proxyHeight &= ~1u;
    if (!dec.open(srcPath, proxyWidth, proxyHeight, true)) return false;
    AvMp4Config cfg;
    cfg.path = proxyOutPath;
    cfg.width = proxyWidth;
    cfg.height = proxyHeight;
    cfg.fps = static_cast<uint32_t>(std::lround(std::clamp(meta.fps, 1.0, 120.0)));
    cfg.audioChannels = 0;
    cfg.sampleRate = 0;
    cfg.videoBitrate = 3000000;
    AvMp4Writer w;
    if (!w.open(cfg)) return false;
    const double fps = static_cast<double>(cfg.fps);
    const double dur = meta.durationSec > 0.0 ? meta.durationSec : 1.0 / fps;
    const uint64_t frames = static_cast<uint64_t>(std::ceil(dur * fps));
    VideoFrameRGBA f;
    bool ok = true;
    for (uint64_t i = 0; i < frames && ok; ++i) {
        if (!dec.decodeAt(static_cast<double>(i) / fps, f)) break;
        ok = w.writeVideoRGBA(f.pixels.data());
    }
    return w.close() && ok && w.videoFramesWritten() > 0;
}

bool extractAudioToWav(const std::string& videoPath, const std::string& outWavPath, uint32_t sampleRate,
                       const std::string&) {
    if (videoPath.empty() || outWavPath.empty() || sampleRate == 0) return false;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, videoPath.c_str(), nullptr, nullptr) < 0) return false;
    bool ok = false;
    AVCodecContext* cc = nullptr;
    SwrContext* swr = nullptr;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* fr = av_frame_alloc();
    core::WavWriter wav;
    do {
        if (avformat_find_stream_info(fmt, nullptr) < 0) break;
        const AVCodec* codec = nullptr;
        const int aidx = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
        if (aidx < 0 || !codec) break;
        cc = avcodec_alloc_context3(codec);
        if (!cc || avcodec_parameters_to_context(cc, fmt->streams[aidx]->codecpar) < 0) break;
        if (avcodec_open2(cc, codec, nullptr) < 0) break;
        AVChannelLayout outLayout;
        av_channel_layout_default(&outLayout, 2);
        AVChannelLayout inLayout;
        if (av_channel_layout_copy(&inLayout, &cc->ch_layout) < 0 || inLayout.nb_channels == 0) {
            av_channel_layout_default(&inLayout, std::max(1, cc->ch_layout.nb_channels));
        }
        const int sr = swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_FLT, static_cast<int>(sampleRate),
                                           &inLayout, cc->sample_fmt, cc->sample_rate, 0, nullptr);
        av_channel_layout_uninit(&inLayout);
        if (sr < 0 || !swr || swr_init(swr) < 0) break;
        if (!wav.open(outWavPath, sampleRate, 2)) break;
        std::vector<float> buf;
        auto drain = [&](bool flush) {
            for (;;) {
                const int r = avcodec_receive_frame(cc, fr);
                if (r < 0) break;
                const int maxOut = swr_get_out_samples(swr, fr->nb_samples) + 64;
                buf.resize(static_cast<size_t>(maxOut) * 2);
                uint8_t* o[1] = {reinterpret_cast<uint8_t*>(buf.data())};
                const int n = swr_convert(swr, o, maxOut, const_cast<const uint8_t**>(fr->extended_data), fr->nb_samples);
                if (n > 0) wav.writeInterleavedFloat(buf.data(), static_cast<size_t>(n));
                av_frame_unref(fr);
            }
            (void)flush;
        };
        while (av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == aidx && avcodec_send_packet(cc, pkt) >= 0) drain(false);
            av_packet_unref(pkt);
        }
        avcodec_send_packet(cc, nullptr);
        drain(true);
        buf.resize(static_cast<size_t>(swr_get_out_samples(swr, 0) + 64) * 2);
        uint8_t* o[1] = {reinterpret_cast<uint8_t*>(buf.data())};
        const int tail = swr_convert(swr, o, static_cast<int>(buf.size() / 2), nullptr, 0);
        if (tail > 0) wav.writeInterleavedFloat(buf.data(), static_cast<size_t>(tail));
        ok = true;
    } while (false);
    if (wav.isOpen()) ok = wav.close() && ok;
    if (swr) swr_free(&swr);
    if (cc) avcodec_free_context(&cc);
    av_packet_free(&pkt);
    av_frame_free(&fr);
    avformat_close_input(&fmt);
    return ok;
}

// ============================================================================
// LiveCameraCapture (MF + Win32 SCRCPY Window Capture + Synthetic CI Camera)
// ============================================================================
namespace {
inline uint8_t clampByte(int v) noexcept {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

inline void yuv709ToRgba(int yVal, int uVal, int vVal, uint8_t* dst) noexcept {
    const int c = std::max(0, yVal - 16);
    const int d = uVal - 128;
    const int e = vVal - 128;
    dst[0] = clampByte((298 * c + 459 * e + 128) >> 8);
    dst[1] = clampByte((298 * c - 55 * d - 136 * e + 128) >> 8);
    dst[2] = clampByte((298 * c + 541 * d + 128) >> 8);
    dst[3] = 255u;
}
} // namespace

struct LiveCameraCapture::Impl {
    enum class Mode { None, Synthetic, Win32Window, MediaFoundation };
    Mode mode{Mode::None};
    bool opened{false};
    std::atomic<bool> deviceLost{false};
    std::string devId;
    uint32_t width{0};
    uint32_t height{0};
    double fps{30.0};

    // Synthetic camera state
    uint64_t synthCounter{0};
    uint8_t synthSeed{0};
    std::chrono::steady_clock::time_point synthStart{};
    std::chrono::steady_clock::time_point synthNextFrame{};

#ifdef _WIN32
    HWND captureHwnd{nullptr};
    bool comInit{false};
    bool mfInit{false};
    IMFSourceReader* reader{nullptr};
    GUID activeSubtype{};
    LONG defaultStride{0};
#endif
};

LiveCameraCapture::LiveCameraCapture() : impl_(std::make_unique<Impl>()) {}
LiveCameraCapture::~LiveCameraCapture() { close(); }

bool LiveCameraCapture::isOpen() const noexcept { return impl_->opened; }
bool LiveCameraCapture::isDeviceLost() const noexcept { return impl_->deviceLost.load(); }
uint32_t LiveCameraCapture::actualWidth() const noexcept { return impl_->width; }
uint32_t LiveCameraCapture::actualHeight() const noexcept { return impl_->height; }
double LiveCameraCapture::actualFps() const noexcept { return impl_->fps; }
const std::string& LiveCameraCapture::deviceId() const noexcept { return impl_->devId; }

bool LiveCameraCapture::open(const std::string& deviceSymbolicLink,
                             uint32_t targetWidth,
                             uint32_t targetHeight,
                             double targetFps) {
    close();
    targetWidth = std::max<uint32_t>(160u, targetWidth & ~1u);
    targetHeight = std::max<uint32_t>(90u, targetHeight & ~1u);
    targetFps = std::clamp(targetFps, 1.0, 120.0);

    // 1) Cross-platform deterministic synthetic camera for automated CI & E2E verification
    if (deviceSymbolicLink.rfind("synthetic:", 0) == 0) {
        impl_->mode = Impl::Mode::Synthetic;
        impl_->devId = deviceSymbolicLink;
        impl_->width = targetWidth;
        impl_->height = targetHeight;
        impl_->fps = targetFps;
        impl_->synthCounter = 0;
        uint32_t h = 2166136261u;
        for (unsigned char c : deviceSymbolicLink) h = (h ^ c) * 16777619u;
        impl_->synthSeed = static_cast<uint8_t>(40u + (h % 180u));
        impl_->synthStart = std::chrono::steady_clock::now();
        impl_->synthNextFrame = impl_->synthStart;
        impl_->deviceLost = false;
        impl_->opened = true;
        return true;
    }

#ifndef _WIN32
    return false;
#else
    // 2) Direct Win32 Window capture ("hwnd:<hex>") for SCRCPY & app windows without virtual-cam drivers
    if (deviceSymbolicLink.rfind("hwnd:", 0) == 0) {
        unsigned long long raw = 0;
        if (std::sscanf(deviceSymbolicLink.c_str() + 5, "%llx", &raw) != 1 || raw == 0) return false;
        HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(raw));
        if (!IsWindow(hwnd)) return false;
        RECT rc{};
        if (!GetClientRect(hwnd, &rc) || (rc.right - rc.left) < 32 || (rc.bottom - rc.top) < 32) return false;
        impl_->mode = Impl::Mode::Win32Window;
        impl_->captureHwnd = hwnd;
        impl_->devId = deviceSymbolicLink;
        impl_->width = static_cast<uint32_t>((rc.right - rc.left) & ~1);
        impl_->height = static_cast<uint32_t>((rc.bottom - rc.top) & ~1);
        impl_->fps = targetFps;
        impl_->synthStart = std::chrono::steady_clock::now();
        impl_->synthNextFrame = impl_->synthStart;
        impl_->deviceLost = false;
        impl_->opened = true;
        return true;
    }

    // 3) Windows Media Foundation physical/virtual camera (USB webcam, OBS Virtual Camera, etc.)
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
    MFCreateAttributes(&readerAttrs, 2);
    if (readerAttrs) {
        readerAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }

    hr = MFCreateSourceReaderFromMediaSource(source, readerAttrs, &impl_->reader);
    if (readerAttrs) readerAttrs->Release();
    source->Release();
    if (FAILED(hr) || !impl_->reader) { close(); return false; }

    const DWORD kStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

    // Select closest native camera mode (resolution + FPS) first so the hardware sensor configures properly
    IMFMediaType* bestNative = nullptr;
    double bestScore = 1e18;
    for (DWORD idx = 0; idx < 128; ++idx) {
        IMFMediaType* mt = nullptr;
        const HRESULT nhr = impl_->reader->GetNativeMediaType(kStream, idx, &mt);
        if (nhr == MF_E_NO_MORE_TYPES || FAILED(nhr) || !mt) break;
        UINT32 nw = 0, nh = 0, fnum = 30, fden = 1;
        MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &nw, &nh);
        MFGetAttributeRatio(mt, MF_MT_FRAME_RATE, &fnum, &fden);
        const double nfps = (fden > 0) ? (static_cast<double>(fnum) / static_cast<double>(fden)) : 30.0;
        const double sizeDiff = std::abs(static_cast<double>(nw) - targetWidth) +
                                std::abs(static_cast<double>(nh) - targetHeight);
        const double fpsDiff = std::abs(nfps - targetFps) * 20.0;
        const double score = sizeDiff + fpsDiff;
        if (nw >= 160 && nh >= 90 && score < bestScore) {
            bestScore = score;
            if (bestNative) bestNative->Release();
            bestNative = mt;
        } else {
            mt->Release();
        }
    }

    UINT32 chosenW = targetWidth, chosenH = targetHeight;
    UINT32 chosenNum = static_cast<UINT32>(std::lround(targetFps * 1000.0)), chosenDen = 1000;
    if (bestNative) {
        MFGetAttributeSize(bestNative, MF_MT_FRAME_SIZE, &chosenW, &chosenH);
        MFGetAttributeRatio(bestNative, MF_MT_FRAME_RATE, &chosenNum, &chosenDen);
        impl_->reader->SetCurrentMediaType(kStream, nullptr, bestNative);
        bestNative->Release();
    }

    // Negotiate uncompressed output media type in priority order, checking HRESULT every time (CRIT-04)
    const GUID preferredSubtypes[] = {MFVideoFormat_RGB32, MFVideoFormat_NV12, MFVideoFormat_YUY2};
    bool negotiated = false;
    for (const GUID& sub : preferredSubtypes) {
        IMFMediaType* req = nullptr;
        if (SUCCEEDED(MFCreateMediaType(&req)) && req) {
            req->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            req->SetGUID(MF_MT_SUBTYPE, sub);
            MFSetAttributeSize(req, MF_MT_FRAME_SIZE, chosenW, chosenH);
            MFSetAttributeRatio(req, MF_MT_FRAME_RATE, chosenNum, chosenDen);
            const HRESULT shr = impl_->reader->SetCurrentMediaType(kStream, nullptr, req);
            req->Release();
            if (SUCCEEDED(shr)) {
                negotiated = true;
                break;
            }
        }
    }
    if (!negotiated) {
        // Retry without forcing frame rate ratio (some virtual cameras reject explicit MF_MT_FRAME_RATE)
        for (const GUID& sub : preferredSubtypes) {
            IMFMediaType* req = nullptr;
            if (SUCCEEDED(MFCreateMediaType(&req)) && req) {
                req->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                req->SetGUID(MF_MT_SUBTYPE, sub);
                const HRESULT shr = impl_->reader->SetCurrentMediaType(kStream, nullptr, req);
                req->Release();
                if (SUCCEEDED(shr)) {
                    negotiated = true;
                    break;
                }
            }
        }
    }

    IMFMediaType* activeType = nullptr;
    if (FAILED(impl_->reader->GetCurrentMediaType(kStream, &activeType)) || !activeType) {
        close();
        return false;
    }
    UINT32 w = chosenW, h = chosenH, fnum = chosenNum, fden = chosenDen;
    MFGetAttributeSize(activeType, MF_MT_FRAME_SIZE, &w, &h);
    MFGetAttributeRatio(activeType, MF_MT_FRAME_RATE, &fnum, &fden);
    activeType->GetGUID(MF_MT_SUBTYPE, &impl_->activeSubtype);

    UINT32 rawStride = 0;
    if (SUCCEEDED(activeType->GetUINT32(MF_MT_DEFAULT_STRIDE, &rawStride))) {
        impl_->defaultStride = static_cast<LONG>(static_cast<INT32>(rawStride));
    } else {
        LONG calcStride = 0;
        if (SUCCEEDED(MFGetStrideForBitmapInfoHeader(impl_->activeSubtype.Data1, w, &calcStride))) {
            impl_->defaultStride = calcStride;
        } else {
            impl_->defaultStride = static_cast<LONG>(w * 4);
        }
    }
    activeType->Release();

    if (!IsEqualGUID(impl_->activeSubtype, MFVideoFormat_RGB32) &&
        !IsEqualGUID(impl_->activeSubtype, MFVideoFormat_ARGB32) &&
        !IsEqualGUID(impl_->activeSubtype, MFVideoFormat_NV12) &&
        !IsEqualGUID(impl_->activeSubtype, MFVideoFormat_YUY2)) {
        close();
        return false;
    }

    impl_->mode = Impl::Mode::MediaFoundation;
    impl_->devId = deviceSymbolicLink;
    impl_->width = w;
    impl_->height = h;
    impl_->fps = (fden > 0) ? (static_cast<double>(fnum) / static_cast<double>(fden)) : targetFps;
    impl_->deviceLost = false;
    impl_->opened = true;
    return true;
#endif
}

bool LiveCameraCapture::readFrame(VideoFrameRGBA& outFrame) {
    if (!impl_->opened || impl_->deviceLost.load()) return false;

    if (impl_->mode == Impl::Mode::Synthetic) {
        const auto now = std::chrono::steady_clock::now();
        if (now < impl_->synthNextFrame) {
            std::this_thread::sleep_until(impl_->synthNextFrame);
        }
        const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(1.0 / std::max(1.0, impl_->fps)));
        impl_->synthNextFrame += step;
        if (impl_->synthNextFrame < now - step * 2) impl_->synthNextFrame = now;

        const uint32_t w = impl_->width;
        const uint32_t h = impl_->height;
        outFrame.allocate(w, h);
        outFrame.ptsSeconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - impl_->synthStart).count();
        const uint8_t idxByte = static_cast<uint8_t>((impl_->synthCounter * 5u) & 0xFFu);
        const uint32_t barX = static_cast<uint32_t>((impl_->synthCounter * 8u) % std::max<uint32_t>(1u, w));
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t p = (static_cast<size_t>(y) * w + x) * 4;
                const bool onBar = (x >= barX && x < barX + 16u);
                outFrame.pixels[p + 0] = onBar ? 250u : impl_->synthSeed;
                outFrame.pixels[p + 1] = onBar ? 250u : idxByte;
                outFrame.pixels[p + 2] = static_cast<uint8_t>((x * 255u) / std::max<uint32_t>(1u, w));
                outFrame.pixels[p + 3] = 255u;
            }
        }
        ++impl_->synthCounter;
        return true;
    }

#ifndef _WIN32
    (void)outFrame;
    return false;
#else
    if (impl_->mode == Impl::Mode::Win32Window) {
        if (!IsWindow(impl_->captureHwnd)) {
            impl_->deviceLost = true;
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now < impl_->synthNextFrame) {
            std::this_thread::sleep_until(impl_->synthNextFrame);
        }
        const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(1.0 / std::max(1.0, impl_->fps)));
        impl_->synthNextFrame += step;
        if (impl_->synthNextFrame < now - step * 2) impl_->synthNextFrame = now;

        RECT rc{};
        if (!GetClientRect(impl_->captureHwnd, &rc)) return false;
        const uint32_t w = static_cast<uint32_t>(std::max<LONG>(32, (rc.right - rc.left) & ~1));
        const uint32_t h = static_cast<uint32_t>(std::max<LONG>(32, (rc.bottom - rc.top) & ~1));
        impl_->width = w;
        impl_->height = h;

        HDC winDc = GetDC(impl_->captureHwnd);
        if (!winDc) return false;
        HDC memDc = CreateCompatibleDC(winDc);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(w);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(h); // top-down DIB
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        bool ok = false;
        if (dib && bits) {
            HGDIOBJ old = SelectObject(memDc, dib);
            // PW_RENDERFULLCONTENT (2) captures DWM/SDL2/Direct3D windows such as SCRCPY
            if (!PrintWindow(impl_->captureHwnd, memDc, 2)) {
                BitBlt(memDc, 0, 0, static_cast<int>(w), static_cast<int>(h), winDc, 0, 0, SRCCOPY);
            }
            outFrame.allocate(w, h);
            outFrame.ptsSeconds = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - impl_->synthStart).count();
            const auto* src = static_cast<const uint8_t*>(bits);
            const size_t pixels = static_cast<size_t>(w) * h;
            for (size_t i = 0; i < pixels; ++i) {
                outFrame.pixels[i * 4 + 0] = src[i * 4 + 2];
                outFrame.pixels[i * 4 + 1] = src[i * 4 + 1];
                outFrame.pixels[i * 4 + 2] = src[i * 4 + 0];
                outFrame.pixels[i * 4 + 3] = 255u;
            }
            SelectObject(memDc, old);
            ok = true;
        }
        if (dib) DeleteObject(dib);
        if (memDc) DeleteDC(memDc);
        ReleaseDC(impl_->captureHwnd, winDc);
        return ok;
    }

    if (!impl_->reader) return false;
    DWORD streamIdx = 0, flags = 0;
    LONGLONG ts = 0;
    IMFSample* sample = nullptr;
    const HRESULT rhr = impl_->reader->ReadSample(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &streamIdx, &flags, &ts, &sample);
    if (FAILED(rhr) || (flags & MF_SOURCE_READERF_ERROR) != 0) {
        impl_->deviceLost = true;
        if (sample) sample->Release();
        return false;
    }
    if (!sample) return false;

    IMFMediaBuffer* buf = nullptr;
    bool ok = false;
    if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
        IMF2DBuffer* buf2d = nullptr;
        BYTE* scan0 = nullptr;
        LONG pitch = impl_->defaultStride;
        BYTE* rawData = nullptr;
        DWORD maxLen = 0, curLen = 0;
        bool locked2d = false;
        bool locked1d = false;

        if (SUCCEEDED(buf->QueryInterface(__uuidof(IMF2DBuffer), reinterpret_cast<void**>(&buf2d))) && buf2d) {
            if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch)) && scan0) {
                locked2d = true;
            }
        }
        if (!locked2d) {
            if (SUCCEEDED(buf->Lock(&rawData, &maxLen, &curLen)) && rawData) {
                locked1d = true;
                if (pitch < 0) {
                    const size_t absPitch = static_cast<size_t>(-pitch);
                    if (curLen >= absPitch * impl_->height) {
                        scan0 = rawData + absPitch * (impl_->height - 1);
                    }
                } else {
                    if (pitch == 0) pitch = static_cast<LONG>(impl_->width * 4);
                    scan0 = rawData;
                }
            }
        }

        if (scan0) {
            const uint32_t w = impl_->width;
            const uint32_t h = impl_->height;
            outFrame.allocate(w, h);
            outFrame.ptsSeconds = static_cast<double>(ts) / 10000000.0;

            if (IsEqualGUID(impl_->activeSubtype, MFVideoFormat_RGB32) ||
                IsEqualGUID(impl_->activeSubtype, MFVideoFormat_ARGB32)) {
                const size_t absPitch = static_cast<size_t>(std::abs(pitch));
                if (locked2d || curLen >= absPitch * h) {
                    for (uint32_t y = 0; y < h; ++y) {
                        const BYTE* row = scan0 + static_cast<ptrdiff_t>(y) * pitch;
                        uint8_t* dst = &outFrame.pixels[static_cast<size_t>(y) * w * 4];
                        for (uint32_t x = 0; x < w; ++x) {
                            dst[x * 4 + 0] = row[x * 4 + 2];
                            dst[x * 4 + 1] = row[x * 4 + 1];
                            dst[x * 4 + 2] = row[x * 4 + 0];
                            dst[x * 4 + 3] = 255u;
                        }
                    }
                    ok = true;
                }
            } else if (IsEqualGUID(impl_->activeSubtype, MFVideoFormat_NV12)) {
                const LONG uvPitch = (pitch > 0) ? pitch : static_cast<LONG>(w);
                const BYTE* yBase = scan0;
                const BYTE* uvBase = scan0 + static_cast<size_t>(uvPitch) * h;
                if (locked2d || curLen >= static_cast<size_t>(uvPitch) * h * 3 / 2) {
                    for (uint32_t y = 0; y < h; ++y) {
                        const BYTE* yRow = yBase + static_cast<size_t>(y) * uvPitch;
                        const BYTE* uvRow = uvBase + static_cast<size_t>(y / 2) * uvPitch;
                        uint8_t* dst = &outFrame.pixels[static_cast<size_t>(y) * w * 4];
                        for (uint32_t x = 0; x < w; ++x) {
                            const uint32_t uvIdx = (x & ~1u);
                            yuv709ToRgba(yRow[x], uvRow[uvIdx], uvRow[uvIdx + 1], &dst[x * 4]);
                        }
                    }
                    ok = true;
                }
            } else if (IsEqualGUID(impl_->activeSubtype, MFVideoFormat_YUY2)) {
                const LONG rowPitch = (pitch > 0) ? pitch : static_cast<LONG>(w * 2);
                if (locked2d || curLen >= static_cast<size_t>(rowPitch) * h) {
                    for (uint32_t y = 0; y < h; ++y) {
                        const BYTE* row = scan0 + static_cast<size_t>(y) * rowPitch;
                        uint8_t* dst = &outFrame.pixels[static_cast<size_t>(y) * w * 4];
                        for (uint32_t x = 0; x + 1 < w; x += 2) {
                            const int y0 = row[x * 2 + 0];
                            const int u0 = row[x * 2 + 1];
                            const int y1 = row[x * 2 + 2];
                            const int v0 = row[x * 2 + 3];
                            yuv709ToRgba(y0, u0, v0, &dst[x * 4]);
                            yuv709ToRgba(y1, u0, v0, &dst[(x + 1) * 4]);
                        }
                    }
                    ok = true;
                }
            }
        }

        if (locked2d && buf2d) buf2d->Unlock2D();
        if (locked1d) buf->Unlock();
        if (buf2d) buf2d->Release();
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
    impl_->captureHwnd = nullptr;
#endif
    impl_->mode = Impl::Mode::None;
    impl_->opened = false;
    impl_->deviceLost = false;
}

} // namespace atlas::video
