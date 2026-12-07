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
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>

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
        // flush resampler tail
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
