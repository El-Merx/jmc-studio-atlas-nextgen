#include "atlas/video/av_mp4_writer.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cstring>

namespace atlas::video {

std::vector<std::string> h264EncoderChain() {
    // HW encoders first; h264_mf = Windows Media Foundation (present in LGPL builds);
    // libopenh264 (BSD, LGPL-compatible); libx264 only when the *system* FFmpeg provides it (Linux CI);
    // mpeg4 is a last-resort fallback that is always bitrate-controlled.
    return {"h264_nvenc", "h264_qsv", "h264_amf", "h264_mf", "libopenh264", "libx264", "mpeg4"};
}

namespace {
AVPixelFormat pickPixFmt(const AVCodec* codec) {
    const AVPixelFormat* list = nullptr;
#if LIBAVCODEC_VERSION_MAJOR < 61
    list = codec->pix_fmts;
#else
    int n = 0;
    if (avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_PIX_FORMAT, 0,
                                     reinterpret_cast<const void**>(&list), &n) < 0) list = nullptr;
#endif
    if (!list) return AV_PIX_FMT_YUV420P;
    for (const AVPixelFormat* p = list; *p != AV_PIX_FMT_NONE; ++p) if (*p == AV_PIX_FMT_YUV420P) return *p;
    for (const AVPixelFormat* p = list; *p != AV_PIX_FMT_NONE; ++p) if (*p == AV_PIX_FMT_NV12) return *p;
    return list[0];
}

AVCodecContext* openVideoCodec(const std::string& name, uint32_t w, uint32_t h, uint32_t fps, uint32_t bitrate,
                               bool globalHeader, AVPixelFormat* outFmt) {
    const AVCodec* codec = avcodec_find_encoder_by_name(name.c_str());
    if (!codec) return nullptr;
    AVCodecContext* c = avcodec_alloc_context3(codec);
    if (!c) return nullptr;
    c->width = static_cast<int>(w);
    c->height = static_cast<int>(h);
    c->time_base = AVRational{1, static_cast<int>(fps)};
    c->framerate = AVRational{static_cast<int>(fps), 1};
    c->pix_fmt = pickPixFmt(codec);
    c->bit_rate = bitrate;
    c->rc_max_rate = bitrate;
    c->rc_buffer_size = static_cast<int>(bitrate);
    c->gop_size = static_cast<int>(fps) * 2;
    c->max_b_frames = 0;
    if (globalHeader) c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (name == "libx264") av_opt_set(c->priv_data, "preset", "veryfast", 0);
    if (name == "h264_nvenc") { av_opt_set(c->priv_data, "preset", "p4", 0); av_opt_set(c->priv_data, "rc", "cbr", 0); }
    if (name == "h264_mf") av_opt_set(c->priv_data, "rate_control", "cbr", 0);
    if (avcodec_open2(c, codec, nullptr) < 0) { avcodec_free_context(&c); return nullptr; }
    *outFmt = c->pix_fmt;
    return c;
}
} // namespace

bool probeVideoEncoder(const std::string& name, uint32_t w, uint32_t h, uint32_t fps) {
    AVPixelFormat fmt = AV_PIX_FMT_YUV420P;
    AVCodecContext* c = openVideoCodec(name, w, h, fps, 8000000, false, &fmt);
    if (!c) return false;
    bool ok = false;
    AVFrame* f = av_frame_alloc();
    f->format = fmt; f->width = static_cast<int>(w); f->height = static_cast<int>(h);
    if (av_frame_get_buffer(f, 0) == 0) {
        av_frame_make_writable(f);
        for (int p = 0; p < 3 && f->data[p]; ++p) {
            const int ph = (p == 0) ? static_cast<int>(h) : static_cast<int>(h) / 2;
            std::memset(f->data[p], p == 0 ? 16 : 128, static_cast<size_t>(f->linesize[p]) * ph);
        }
        AVPacket* pkt = av_packet_alloc();
        for (int i = 0; i < 4 && !ok; ++i) {
            f->pts = i;
            if (avcodec_send_frame(c, f) < 0) break;
            if (avcodec_receive_packet(c, pkt) == 0) { ok = true; av_packet_unref(pkt); }
        }
        if (!ok && avcodec_send_frame(c, nullptr) >= 0) {
            while (avcodec_receive_packet(c, pkt) == 0) { ok = true; av_packet_unref(pkt); }
        }
        av_packet_free(&pkt);
    }
    av_frame_free(&f);
    avcodec_free_context(&c);
    return ok;
}

struct AvMp4Writer::Impl {
    AvMp4Config cfg;
    AVFormatContext* fmt{nullptr};
    AVStream* vst{nullptr};
    AVStream* ast{nullptr};
    AVCodecContext* vctx{nullptr};
    AVCodecContext* actx{nullptr};
    SwsContext* sws{nullptr};
    AVFrame* vframe{nullptr};
    AVFrame* aframe{nullptr};
    AVPacket* pkt{nullptr};
    AVPixelFormat vpix{AV_PIX_FMT_YUV420P};
    std::string encName, err;
    int64_t vpts{0};
    int64_t apts{0};
    std::vector<float> aPending; // interleaved
    bool headerWritten{false};
    bool opened{false};

    bool drain(AVCodecContext* c, AVStream* st) {
        for (;;) {
            const int r = avcodec_receive_packet(c, pkt);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
            if (r < 0) { err = "avcodec_receive_packet failed"; return false; }
            av_packet_rescale_ts(pkt, c->time_base, st->time_base);
            pkt->stream_index = st->index;
            if (av_interleaved_write_frame(fmt, pkt) < 0) { err = "av_interleaved_write_frame failed"; av_packet_unref(pkt); return false; }
        }
    }

    bool encodeAudioFrames(bool flush) {
        const size_t ch = cfg.audioChannels;
        const size_t fs = static_cast<size_t>(actx->frame_size > 0 ? actx->frame_size : 1024);
        while (aPending.size() / ch >= fs || (flush && !aPending.empty())) {
            const size_t n = std::min(fs, aPending.size() / ch);
            if (av_frame_make_writable(aframe) < 0) return false;
            aframe->nb_samples = static_cast<int>(fs);
            for (size_t c = 0; c < ch; ++c) {
                float* dst = reinterpret_cast<float*>(aframe->data[c]);
                for (size_t i = 0; i < fs; ++i) dst[i] = (i < n) ? aPending[i * ch + c] : 0.0f;
            }
            aframe->pts = apts;
            apts += static_cast<int64_t>(n);
            if (n < fs) {
                // Last partial frame: let the encoder see only real samples so no padding is audible/measured.
                aframe->nb_samples = static_cast<int>(n);
            }
            if (avcodec_send_frame(actx, aframe) < 0) { err = "audio send_frame failed"; return false; }
            if (!drain(actx, ast)) return false;
            aPending.erase(aPending.begin(), aPending.begin() + static_cast<std::ptrdiff_t>(n * ch));
            aframe->nb_samples = static_cast<int>(fs);
        }
        return true;
    }
};

AvMp4Writer::AvMp4Writer() : impl_(std::make_unique<Impl>()) {}
AvMp4Writer::~AvMp4Writer() { close(); }
const std::string& AvMp4Writer::videoEncoderName() const noexcept { return impl_->encName; }
const std::string& AvMp4Writer::lastError() const noexcept { return impl_->err; }
uint64_t AvMp4Writer::videoFramesWritten() const noexcept { return static_cast<uint64_t>(impl_->vpts); }
uint64_t AvMp4Writer::audioFramesWritten() const noexcept { return static_cast<uint64_t>(impl_->apts); }

bool AvMp4Writer::open(const AvMp4Config& cfg) {
    Impl& d = *impl_;
    d.cfg = cfg;
    if (avformat_alloc_output_context2(&d.fmt, nullptr, "mp4", cfg.path.c_str()) < 0 || !d.fmt) { d.err = "alloc output context"; return false; }
    const bool global = (d.fmt->oformat->flags & AVFMT_GLOBALHEADER) != 0;

    std::vector<std::string> chain;
    if (!cfg.preferredEncoder.empty()) chain.push_back(cfg.preferredEncoder);
    for (auto& n : h264EncoderChain()) if (n != cfg.preferredEncoder) chain.push_back(n);
    for (const auto& name : chain) {
        // Only accept an encoder that provably encodes frames on this machine.
        if (!probeVideoEncoder(name, cfg.width, cfg.height, cfg.fps)) continue;
        d.vctx = openVideoCodec(name, cfg.width, cfg.height, cfg.fps, cfg.videoBitrate, global, &d.vpix);
        if (d.vctx) { d.encName = name; break; }
    }
    if (!d.vctx) { d.err = "No usable H.264/MPEG-4 video encoder found"; return false; }

    d.vst = avformat_new_stream(d.fmt, nullptr);
    if (!d.vst) { d.err = "new video stream"; return false; }
    d.vst->time_base = d.vctx->time_base;
    d.vst->avg_frame_rate = d.vctx->framerate;
    avcodec_parameters_from_context(d.vst->codecpar, d.vctx);

    if (cfg.audioChannels > 0 && cfg.sampleRate > 0) {
        const AVCodec* acodec = avcodec_find_encoder_by_name("aac");
        if (!acodec) { d.err = "AAC encoder missing"; return false; }
        d.actx = avcodec_alloc_context3(acodec);
        d.actx->sample_rate = static_cast<int>(cfg.sampleRate);
        av_channel_layout_default(&d.actx->ch_layout, static_cast<int>(cfg.audioChannels));
        d.actx->sample_fmt = AV_SAMPLE_FMT_FLTP;
        d.actx->bit_rate = cfg.audioBitrate;
        d.actx->time_base = AVRational{1, static_cast<int>(cfg.sampleRate)};
        if (global) d.actx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (avcodec_open2(d.actx, acodec, nullptr) < 0) { d.err = "open AAC"; return false; }
        d.ast = avformat_new_stream(d.fmt, nullptr);
        d.ast->time_base = d.actx->time_base;
        avcodec_parameters_from_context(d.ast->codecpar, d.actx);
    }

    if (!(d.fmt->oformat->flags & AVFMT_NOFILE) && avio_open(&d.fmt->pb, cfg.path.c_str(), AVIO_FLAG_WRITE) < 0) {
        d.err = "cannot open output file (check folder permissions): " + cfg.path;
        return false;
    }
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "movflags", "+faststart", 0);
    if (avformat_write_header(d.fmt, &opts) < 0) { av_dict_free(&opts); d.err = "write header"; return false; }
    av_dict_free(&opts);
    d.headerWritten = true;

    d.vframe = av_frame_alloc();
    d.vframe->format = d.vpix; d.vframe->width = d.vctx->width; d.vframe->height = d.vctx->height;
    av_frame_get_buffer(d.vframe, 0);
    if (d.actx) {
        d.aframe = av_frame_alloc();
        d.aframe->format = AV_SAMPLE_FMT_FLTP; d.aframe->sample_rate = d.actx->sample_rate;
        av_channel_layout_copy(&d.aframe->ch_layout, &d.actx->ch_layout);
        d.aframe->nb_samples = d.actx->frame_size > 0 ? d.actx->frame_size : 1024;
        av_frame_get_buffer(d.aframe, 0);
    }
    d.pkt = av_packet_alloc();
    d.sws = sws_getContext(static_cast<int>(cfg.width), static_cast<int>(cfg.height), AV_PIX_FMT_RGBA,
                           d.vctx->width, d.vctx->height, d.vpix, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!d.sws) { d.err = "sws_getContext"; return false; }
    d.opened = true;
    return true;
}

bool AvMp4Writer::writeVideoRGBA(const uint8_t* rgba) {
    Impl& d = *impl_;
    if (!d.opened) return false;
    if (av_frame_make_writable(d.vframe) < 0) return false;
    const uint8_t* src[4] = {rgba, nullptr, nullptr, nullptr};
    const int srcStride[4] = {static_cast<int>(d.cfg.width) * 4, 0, 0, 0};
    sws_scale(d.sws, src, srcStride, 0, static_cast<int>(d.cfg.height), d.vframe->data, d.vframe->linesize);
    d.vframe->pts = d.vpts++;
    if (avcodec_send_frame(d.vctx, d.vframe) < 0) { d.err = "video send_frame failed"; return false; }
    return d.drain(d.vctx, d.vst);
}

bool AvMp4Writer::writeAudioInterleaved(const float* samples, size_t frames) {
    Impl& d = *impl_;
    if (!d.opened || !d.actx || d.cfg.audioChannels == 0) return false;
    d.aPending.insert(d.aPending.end(), samples, samples + frames * d.cfg.audioChannels);
    return d.encodeAudioFrames(false);
}

bool AvMp4Writer::close() {
    Impl& d = *impl_;
    bool ok = true;
    if (d.opened) {
        if (d.actx) ok = d.encodeAudioFrames(true);
        if (d.vctx && avcodec_send_frame(d.vctx, nullptr) >= 0) ok = d.drain(d.vctx, d.vst) && ok;
        if (d.actx && avcodec_send_frame(d.actx, nullptr) >= 0) ok = d.drain(d.actx, d.ast) && ok;
        if (d.headerWritten) av_write_trailer(d.fmt);
        d.opened = false;
    }
    if (d.fmt && !(d.fmt->oformat->flags & AVFMT_NOFILE) && d.fmt->pb) avio_closep(&d.fmt->pb);
    if (d.sws) { sws_freeContext(d.sws); d.sws = nullptr; }
    if (d.vframe) av_frame_free(&d.vframe);
    if (d.aframe) av_frame_free(&d.aframe);
    if (d.pkt) av_packet_free(&d.pkt);
    if (d.vctx) avcodec_free_context(&d.vctx);
    if (d.actx) avcodec_free_context(&d.actx);
    if (d.fmt) { avformat_free_context(d.fmt); d.fmt = nullptr; }
    return ok;
}

} // namespace atlas::video
