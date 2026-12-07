#pragma once
// In-process MP4 (H.264 + AAC) muxer built on the FFmpeg C API (libavformat/libavcodec/libswscale),
// dynamically linked (LGPL). Replaces shell/pipe invocations of ffmpeg.exe (audit CRIT-08/MED-06).
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace atlas::video {

struct AvMp4Config {
    std::string path;
    uint32_t width{1920};
    uint32_t height{1080};
    uint32_t fps{30};
    uint32_t sampleRate{48000};
    uint32_t audioChannels{2};
    uint32_t videoBitrate{16000000};   // 12..18 Mbps range for 1080p
    uint32_t audioBitrate{320000};
    std::string preferredEncoder;      // empty = auto chain
};

/// Candidate H.264 encoder chain, in priority order (HW first, then LGPL software, then fallback).
std::vector<std::string> h264EncoderChain();
/// Returns true only if the encoder can actually open AND encode a frame at this size on this machine.
bool probeVideoEncoder(const std::string& name, uint32_t width, uint32_t height, uint32_t fps);

class AvMp4Writer {
public:
    AvMp4Writer();
    ~AvMp4Writer();
    AvMp4Writer(const AvMp4Writer&) = delete;
    AvMp4Writer& operator=(const AvMp4Writer&) = delete;

    bool open(const AvMp4Config& cfg);
    [[nodiscard]] const std::string& videoEncoderName() const noexcept;
    [[nodiscard]] const std::string& lastError() const noexcept;

    /// RGBA8 frame (width*height*4, tightly packed). PTS = frame counter.
    bool writeVideoRGBA(const uint8_t* rgba);
    /// Interleaved float PCM (frames * audioChannels).
    bool writeAudioInterleaved(const float* samples, size_t frames);
    bool close();

    [[nodiscard]] uint64_t videoFramesWritten() const noexcept;
    [[nodiscard]] uint64_t audioFramesWritten() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace atlas::video
