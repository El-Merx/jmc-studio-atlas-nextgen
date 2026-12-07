#include "atlas/video/persistent_video_decoder.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace atlas::video {

namespace {
constexpr size_t kCacheFrames = 8;
constexpr double kEps = 0.001;

#ifdef _WIN32
AVPixelFormat getHwFormat(AVCodecContext*, const AVPixelFormat* fmts) {
    for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == AV_PIX_FMT_D3D11) return *p;
    }
    for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p) {
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(*p);
        if (d && !(d->flags & AV_PIX_FMT_FLAG_HWACCEL)) return *p;
    }
    return AV_PIX_FMT_NONE;
}
#endif

void rotateRgba(const VideoFrameRGBA& src, int deg, VideoFrameRGBA& dst) {
    // src is (h x w) already scaled to swapped dims; dst is (w x h) rotated by deg (90/180/270 clockwise).
    const uint32_t sw = src.width, sh = src.height;
    if (deg == 180) {
        dst.allocate(sw, sh);
        for (uint32_t y = 0; y < sh; ++y)
            for (uint32_t x = 0; x < sw; ++x)
                std::copy_n(&src.pixels[(static_cast<size_t>(y) * sw + x) * 4], 4,
                            &dst.pixels[(static_cast<size_t>(sh - 1 - y) * sw + (sw - 1 - x)) * 4]);
        return;
    }
    dst.allocate(sh, sw);
    for (uint32_t y = 0; y < sh; ++y) {
        for (uint32_t x = 0; x < sw; ++x) {
            uint32_t dx, dy;
            if (deg == 90) { dx = sh - 1 - y; dy = x; }
            else           { dx = y;          dy = sw - 1 - x; }
            std::copy_n(&src.pixels[(static_cast<size_t>(y) * sw + x) * 4], 4,
                        &dst.pixels[(static_cast<size_t>(dy) * sh + dx) * 4]);
        }
    }
}
} // namespace

struct PersistentVideoDecoder::Impl {
    // ---- libav state (guarded by coreMu) ----
    mutable std::mutex coreMu;
    AVFormatContext* fmt{nullptr};
    AVCodecContext* cc{nullptr};
    AVStream* st{nullptr};
    int vidx{-1};
    AVPacket* pkt{nullptr};
    AVFrame* tmp{nullptr};
    AVFrame* swTmp{nullptr};
    AVFrame* cur{nullptr};
    AVFrame* held{nullptr};
    double curPts{-1.0};
    double heldPts{-1.0};
    bool curValid{false}, heldValid{false}, curConverted{false}, eof{false}, drained{false};
    AVBufferRef* hwDevice{nullptr};
    SwsContext* sws{nullptr};
    uint32_t outW{0}, outH{0};
    double frameDur{1.0 / 30.0};
    VideoFrameRGBA curRgba;
    bool curRgbaValid{false};
    DecoderStats stat;
    std::string err;
    bool opened{false};
    std::string path;

    // ---- async ----
    std::thread worker;
    std::mutex wakeMu;
    std::condition_variable wakeCv;
    std::atomic<bool> running{false};
    std::atomic<double> target{0.0};
    std::atomic<uint64_t> reqSeq{0};
    std::mutex cacheMu;
    std::deque<VideoFrameRGBA> cache;

    void freeAll() {
        if (sws) { sws_freeContext(sws); sws = nullptr; }
        if (cur) av_frame_free(&cur);
        if (held) av_frame_free(&held);
        if (tmp) av_frame_free(&tmp);
        if (swTmp) av_frame_free(&swTmp);
        if (pkt) av_packet_free(&pkt);
        if (cc) avcodec_free_context(&cc);
        if (fmt) avformat_close_input(&fmt);
        if (hwDevice) av_buffer_unref(&hwDevice);
        st = nullptr;
        vidx = -1;
        curValid = heldValid = curConverted = eof = drained = curRgbaValid = false;
        curPts = heldPts = -1.0;
        opened = false;
    }

    bool openInternal(const std::string& p, bool hw) {
        freeAll();
        stat = DecoderStats{};
        if (avformat_open_input(&fmt, p.c_str(), nullptr, nullptr) < 0) { err = "cannot open file"; fmt = nullptr; return false; }
        if (avformat_find_stream_info(fmt, nullptr) < 0) { err = "no stream info"; freeAll(); return false; }
        const AVCodec* codec = nullptr;
        vidx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
        if (vidx < 0 || !codec) { err = "no video stream"; freeAll(); return false; }
        st = fmt->streams[vidx];
        cc = avcodec_alloc_context3(codec);
        if (!cc || avcodec_parameters_to_context(cc, st->codecpar) < 0) { err = "codec ctx"; freeAll(); return false; }
        cc->pkt_timebase = st->time_base;
        bool hwRequested = false;
#ifdef _WIN32
        if (hw && av_hwdevice_ctx_create(&hwDevice, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) >= 0) {
            cc->hw_device_ctx = av_buffer_ref(hwDevice);
            cc->get_format = getHwFormat;
            cc->extra_hw_frames = 8;
            hwRequested = true;
        }
#else
        (void)hw;
#endif
        if (!hwRequested) {
            cc->thread_count = 0; // auto: all logical cores
            cc->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        }
        if (avcodec_open2(cc, codec, nullptr) < 0) { err = "avcodec_open2 failed"; freeAll(); return false; }
        pkt = av_packet_alloc();
        tmp = av_frame_alloc();
        swTmp = av_frame_alloc();
        cur = av_frame_alloc();
        held = av_frame_alloc();
        if (!pkt || !tmp || !swTmp || !cur || !held) { err = "oom"; freeAll(); return false; }

        const AVRational fr = av_guess_frame_rate(fmt, st, nullptr);
        stat.fps = (fr.num > 0 && fr.den > 0) ? av_q2d(fr) : 30.0;
        frameDur = 1.0 / std::max(1.0, stat.fps);
        stat.codec = codec->name;
        stat.sourceWidth = static_cast<uint32_t>(cc->width);
        stat.sourceHeight = static_cast<uint32_t>(cc->height);
        stat.durationSec = (fmt->duration > 0) ? static_cast<double>(fmt->duration) / AV_TIME_BASE : 0.0;
        stat.rotationDegrees = 0;
        const AVPacketSideData* sd = av_packet_side_data_get(
            st->codecpar->coded_side_data, st->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
        if (sd && sd->size >= 9 * sizeof(int32_t)) {
            const double th = av_display_rotation_get(reinterpret_cast<const int32_t*>(sd->data));
            if (!std::isnan(th)) {
                const int r = static_cast<int>(std::lround(-th));
                stat.rotationDegrees = ((r % 360) + 360) % 360;
                if (stat.rotationDegrees % 90 != 0) stat.rotationDegrees = 0;
            }
        }
        opened = true;
        path = p;
        return true;
    }

    double ptsOf(const AVFrame* f) const {
        int64_t ts = f->best_effort_timestamp;
        if (ts == AV_NOPTS_VALUE) ts = f->pts;
        if (ts == AV_NOPTS_VALUE) ts = f->pkt_dts;
        if (ts == AV_NOPTS_VALUE) return curValid ? curPts + frameDur : 0.0;
        const int64_t start = (st->start_time != AV_NOPTS_VALUE) ? st->start_time : 0;
        return static_cast<double>(ts - start) * av_q2d(st->time_base);
    }

    // Decodes the next video frame into `dst` (system memory). Returns false at EOF/error.
    bool readNextRaw(AVFrame* dst, double& pts) {
        for (;;) {
            const int r = avcodec_receive_frame(cc, tmp);
            if (r == 0) {
                AVFrame* src = tmp;
                if (tmp->hw_frames_ctx) {
                    av_frame_unref(swTmp);
                    if (av_hwframe_transfer_data(swTmp, tmp, 0) < 0) { av_frame_unref(tmp); continue; }
                    av_frame_copy_props(swTmp, tmp);
                    src = swTmp;
                    stat.hwAccel = true;
                }
                pts = ptsOf(src == swTmp ? tmp : src);
                av_frame_unref(dst);
                av_frame_move_ref(dst, src);
                av_frame_unref(tmp);
                if (src == swTmp) av_frame_unref(swTmp);
                return true;
            }
            if (r == AVERROR_EOF) { drained = true; return false; }
            if (r != AVERROR(EAGAIN)) { err = "decode error"; return false; }
            if (eof) {
                if (!drained) { avcodec_send_packet(cc, nullptr); drained = true; continue; }
                return false;
            }
            const int rr = av_read_frame(fmt, pkt);
            if (rr < 0) { eof = true; avcodec_send_packet(cc, nullptr); continue; }
            if (pkt->stream_index == vidx) avcodec_send_packet(cc, pkt);
            av_packet_unref(pkt);
        }
    }

    void seekTo(double t) {
        const int64_t ts = static_cast<int64_t>(std::max(0.0, t) / av_q2d(st->time_base)) +
                           ((st->start_time != AV_NOPTS_VALUE) ? st->start_time : 0);
        av_seek_frame(fmt, vidx, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(cc);
        av_frame_unref(cur);
        av_frame_unref(held);
        curValid = heldValid = curConverted = curRgbaValid = false;
        eof = drained = false;
        ++stat.seeks;
    }

    bool advanceTo(double t) {
        const double horizon = heldValid ? heldPts : curPts;
        if (!opened) return false;
        if ((curValid || heldValid) &&
            (t < curPts - kEps || (t > horizon + 2.0 && !(eof && drained)))) {
            seekTo(t);
        }
        for (;;) {
            if (heldValid) {
                if (heldPts <= t + kEps) {
                    if (curValid && !curConverted) ++stat.droppedFrames;
                    av_frame_unref(cur);
                    av_frame_move_ref(cur, held);
                    curPts = heldPts;
                    curValid = true;
                    curConverted = false;
                    curRgbaValid = false;
                    heldValid = false;
                    continue;
                }
                break;
            }
            double p = 0.0;
            if (!readNextRaw(held, p)) break;
            heldPts = p;
            heldValid = true;
        }
        if (!curValid && heldValid) { // t precedes first frame: show the first one
            av_frame_move_ref(cur, held);
            curPts = heldPts;
            curValid = true;
            curConverted = false;
            curRgbaValid = false;
            heldValid = false;
        }
        return curValid;
    }

    bool convertCur() {
        if (!curValid) return false;
        if (curRgbaValid && curRgba.width == outW && curRgba.height == outH) return true;
        const int rot = stat.rotationDegrees;
        const bool swap = (rot == 90 || rot == 270);
        const uint32_t dw = swap ? outH : outW, dh = swap ? outW : outH;
        sws = sws_getCachedContext(sws, cur->width, cur->height, static_cast<AVPixelFormat>(cur->format),
                                   static_cast<int>(dw), static_cast<int>(dh), AV_PIX_FMT_RGBA,
                                   SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws) { err = "sws"; return false; }
        VideoFrameRGBA scaled;
        scaled.allocate(dw, dh);
        uint8_t* dstData[4] = {scaled.pixels.data(), nullptr, nullptr, nullptr};
        int dstLines[4] = {static_cast<int>(dw * 4), 0, 0, 0};
        sws_scale(sws, cur->data, cur->linesize, 0, cur->height, dstData, dstLines);
        if (rot == 0) curRgba = std::move(scaled);
        else rotateRgba(scaled, rot, curRgba);
        curRgba.ptsSeconds = curPts;
        curRgbaValid = true;
        curConverted = true;
        ++stat.decodedFrames;
        return true;
    }

    void workerLoop() {
        double lastTarget = target.load();
        uint64_t seenSeq = 0;
        double lastPublished = -1.0;
        while (running.load()) {
            {
                std::unique_lock<std::mutex> lk(wakeMu);
                wakeCv.wait_for(lk, std::chrono::milliseconds(20), [&] {
                    return !running.load() || reqSeq.load() != seenSeq;
                });
            }
            if (!running.load()) break;
            seenSeq = reqSeq.load();
            const double t = target.load();
            if (std::fabs(t - lastTarget) > 1.0) {
                std::lock_guard<std::mutex> cl(cacheMu);
                cache.clear();
                lastPublished = -1.0;
            }
            lastTarget = t;
            VideoFrameRGBA fresh;
            bool publish = false;
            {
                std::lock_guard<std::mutex> lk(coreMu);
                if (!opened) continue;
                if (advanceTo(t + frameDur) && std::fabs(curPts - lastPublished) > 1e-9 && convertCur()) {
                    fresh = curRgba;
                    lastPublished = curPts;
                    publish = true;
                }
            }
            if (publish) {
                std::lock_guard<std::mutex> cl(cacheMu);
                cache.push_back(std::move(fresh));
                while (cache.size() > kCacheFrames) cache.pop_front();
            }
        }
    }
};

PersistentVideoDecoder::PersistentVideoDecoder() : impl_(std::make_unique<Impl>()) {}
PersistentVideoDecoder::~PersistentVideoDecoder() { close(); }

bool PersistentVideoDecoder::open(const std::string& path, uint32_t outW, uint32_t outH, bool allowHw) {
    close();
    Impl& d = *impl_;
    std::lock_guard<std::mutex> lk(d.coreMu);
    d.outW = std::max<uint32_t>(2, outW);
    d.outH = std::max<uint32_t>(2, outH);
    if (!d.openInternal(path, allowHw)) return false;
    // Validate the first frame; if the HW path fails at runtime, fall back to software decode.
    if (!d.advanceTo(0.0) || !d.convertCur()) {
        if (allowHw && d.hwDevice) {
            if (!d.openInternal(path, false)) return false;
            if (!d.advanceTo(0.0) || !d.convertCur()) { d.err = "first frame decode failed"; d.freeAll(); return false; }
        } else {
            d.err = "first frame decode failed";
            d.freeAll();
            return false;
        }
    }
    return true;
}

void PersistentVideoDecoder::close() {
    stopAsync();
    Impl& d = *impl_;
    std::lock_guard<std::mutex> lk(d.coreMu);
    d.freeAll();
    std::lock_guard<std::mutex> cl(d.cacheMu);
    d.cache.clear();
}

bool PersistentVideoDecoder::isOpen() const noexcept { return impl_->opened; }

void PersistentVideoDecoder::setOutputSize(uint32_t outW, uint32_t outH) {
    Impl& d = *impl_;
    std::lock_guard<std::mutex> lk(d.coreMu);
    outW = std::max<uint32_t>(2, outW);
    outH = std::max<uint32_t>(2, outH);
    if (outW == d.outW && outH == d.outH) return;
    d.outW = outW;
    d.outH = outH;
    d.curRgbaValid = false;
    std::lock_guard<std::mutex> cl(d.cacheMu);
    d.cache.clear();
}

bool PersistentVideoDecoder::decodeAt(double timeSec, VideoFrameRGBA& out) {
    Impl& d = *impl_;
    std::lock_guard<std::mutex> lk(d.coreMu);
    if (!d.opened) return false;
    if (!d.advanceTo(std::max(0.0, timeSec)) || !d.convertCur()) return false;
    out = d.curRgba;
    return true;
}

void PersistentVideoDecoder::startAsync() {
    Impl& d = *impl_;
    if (d.running.exchange(true)) return;
    d.worker = std::thread([this] { impl_->workerLoop(); });
}

void PersistentVideoDecoder::stopAsync() {
    Impl& d = *impl_;
    if (!d.running.exchange(false)) {
        if (d.worker.joinable()) d.worker.join();
        return;
    }
    d.wakeCv.notify_all();
    if (d.worker.joinable()) d.worker.join();
}

void PersistentVideoDecoder::requestTime(double timeSec) noexcept {
    Impl& d = *impl_;
    d.target.store(timeSec);
    d.reqSeq.fetch_add(1);
    d.wakeCv.notify_one();
}

bool PersistentVideoDecoder::latestFrame(double timeSec, VideoFrameRGBA& out) {
    Impl& d = *impl_;
    std::lock_guard<std::mutex> cl(d.cacheMu);
    const VideoFrameRGBA* best = nullptr;
    for (const auto& f : d.cache) {
        if (f.ptsSeconds <= timeSec + 0.5 * d.frameDur) best = &f;
    }
    if (!best && !d.cache.empty()) best = &d.cache.front();
    if (!best) return false;
    if (best->ptsSeconds > timeSec + 1.0 || best->ptsSeconds < timeSec - 2.0) return false;
    out = *best;
    return true;
}

DecoderStats PersistentVideoDecoder::stats() const {
    Impl& d = *impl_;
    std::lock_guard<std::mutex> lk(d.coreMu);
    return d.stat;
}

const std::string& PersistentVideoDecoder::lastError() const noexcept { return impl_->err; }

} // namespace atlas::video
