#include "atlas/video/video_take_recorder.hpp"

#include "atlas/video/av_mp4_writer.hpp"

#include <algorithm>
#include <chrono>

namespace atlas::video {

void LiveFrameHub::start(Reader reader) {
    stop();
    run_ = true;
    lost_ = false;
    seq_ = 0;
    th_ = std::thread([this, rd = std::move(reader)] {
        VideoFrameRGBA f;
        int failures = 0;
        while (run_.load()) {
            if (rd(f) && f.valid()) {
                failures = 0;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    frame_ = f;
                }
                seq_.fetch_add(1);
            } else {
                if (++failures > 200) lost_ = true; // ~2 s of consecutive failures
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    });
}

void LiveFrameHub::stop() {
    run_ = false;
    if (th_.joinable()) th_.join();
}

bool LiveFrameHub::latest(VideoFrameRGBA& out, uint64_t* seq) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!frame_.valid()) return false;
    out = frame_;
    if (seq) *seq = seq_.load();
    return true;
}

struct VideoTakeRecorder::Impl {
    std::thread th;
    std::atomic<bool> stopReq{false};
    VideoTakeStats stats;
    std::unique_ptr<AvMp4Writer> writer;
    uint32_t fps{30};
};

VideoTakeRecorder::VideoTakeRecorder() : impl_(std::make_unique<Impl>()) {}
VideoTakeRecorder::~VideoTakeRecorder() { if (run_.load()) (void)stop(); }

namespace {
// Nearest-neighbour fit to the encoder size (camera may deliver another resolution than requested).
void fitInto(const VideoFrameRGBA& src, uint32_t w, uint32_t h, std::vector<uint8_t>& dst) {
    dst.resize(static_cast<size_t>(w) * h * 4);
    if (src.width == w && src.height == h) {
        std::copy(src.pixels.begin(), src.pixels.end(), dst.begin());
        return;
    }
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t sy = static_cast<uint32_t>(static_cast<uint64_t>(y) * src.height / h);
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t sx = static_cast<uint32_t>(static_cast<uint64_t>(x) * src.width / w);
            std::copy_n(&src.pixels[(static_cast<size_t>(sy) * src.width + sx) * 4], 4,
                        &dst[(static_cast<size_t>(y) * w + x) * 4]);
        }
    }
}
} // namespace

bool VideoTakeRecorder::start(const std::string& mp4Path, uint32_t width, uint32_t height, uint32_t fps,
                              LiveFrameHub* hub, std::function<double()> clockSeconds, uint32_t bitrate,
                              const std::string& preferredEncoder) {
    if (run_.load() || !hub || !clockSeconds || fps == 0) return false;
    Impl& d = *impl_;
    d.stats = VideoTakeStats{};
    d.fps = fps;
    width = std::max<uint32_t>(64u, width & ~1u);
    height = std::max<uint32_t>(64u, height & ~1u);

    AvMp4Config cfg;
    cfg.path = mp4Path;
    cfg.width = width;
    cfg.height = height;
    cfg.fps = fps;
    cfg.audioChannels = 0;
    cfg.sampleRate = 0;
    cfg.videoBitrate = bitrate;
    cfg.preferredEncoder = preferredEncoder;

    d.writer = std::make_unique<AvMp4Writer>();
    if (!d.writer->open(cfg)) {
        d.stats.error = d.writer->lastError();
        d.writer.reset();
        return false;
    }
    d.stopReq = false;
    run_ = true;
    d.th = std::thread([this, hub, clockSeconds = std::move(clockSeconds), width, height, fps] {
        Impl& di = *impl_;
        std::vector<uint8_t> px;
        VideoFrameRGBA cur;
        uint64_t lastSeq = 0, n = 0;
        bool haveFrame = false;
        while (!di.stopReq.load()) {
            const double nowClk = clockSeconds();
            if (nowClk < 0.0) {
                // During count-in pre-roll: keep waiting until audio clock crosses 0.0
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            const double target = static_cast<double>(n) / static_cast<double>(fps);
            if (nowClk < target) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            uint64_t seq = 0;
            if (hub->latest(cur, &seq)) {
                if (haveFrame && seq == lastSeq) ++di.stats.duplicatedFrames;
                else if (haveFrame && seq > lastSeq + 1) di.stats.droppedFrames += seq - lastSeq - 1;
                lastSeq = seq;
                haveFrame = true;
            } else if (!haveFrame) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                if (nowClk > target + 2.0) break;
                continue;
            }
            fitInto(cur, width, height, px);
            if (!di.writer->writeVideoRGBA(px.data())) {
                di.stats.error = di.writer->lastError();
                break;
            }
            ++n;
            // Catch up if the audio clock jumped forward by repeating the frame (keeps exact A/V sync).
            while (!di.stopReq.load()) {
                const double cNow = clockSeconds();
                const double nextTarget = static_cast<double>(n) / static_cast<double>(fps);
                if (cNow >= nextTarget + (0.5 / static_cast<double>(fps)) && (cNow - nextTarget) > 0.25) {
                    if (!di.writer->writeVideoRGBA(px.data())) break;
                    ++di.stats.duplicatedFrames;
                    ++n;
                } else {
                    break;
                }
            }
        }
        di.stats.framesWritten = n;
    });
    return true;
}

VideoTakeStats VideoTakeRecorder::stop() {
    Impl& d = *impl_;
    if (!run_.exchange(false)) return d.stats;
    d.stopReq = true;
    if (d.th.joinable()) d.th.join();
    bool closed = false;
    if (d.writer) {
        closed = d.writer->close();
        d.stats.encoder = d.writer->videoEncoderName();
        d.writer.reset();
    }
    d.stats.durationSec = (d.fps > 0) ? (static_cast<double>(d.stats.framesWritten) / static_cast<double>(d.fps)) : 0.0;
    d.stats.ok = closed && d.stats.framesWritten > 0 && d.stats.error.empty();
    return d.stats;
}

} // namespace atlas::video
