#pragma once

#include "atlas/video/video_types.hpp"

#include <memory>
#include <string>

namespace atlas::video {

struct VideoFileMetadata {
    bool valid{false};
    uint32_t width{0};
    uint32_t height{0};
    double fps{30.0};
    double durationSec{0.0};
    bool hasVideo{false};
    bool hasAudio{false};
    std::string videoCodec;
    std::string audioCodec;
};

/// Resolves a bundled multimedia binary (e.g. "ffmpeg" / "ffprobe") next to the executable first,
/// falling back to PATH so end users never need FFmpeg pre-installed.
[[nodiscard]] std::string resolveBundledToolPath(const std::string& toolName);

/// Probes a real video/audio file using ffprobe.
[[nodiscard]] VideoFileMetadata probeVideoFile(const std::string& filePath,
                                               const std::string& ffprobeExe = "");

/// Decodes a single real RGBA frame from `filePath` at `timestampSec` scaled to (targetW x targetH)
/// via a streaming pipe (zero temporary files on disk).
bool decodeVideoFrameAt(const std::string& filePath,
                        double timestampSec,
                        uint32_t targetW,
                        uint32_t targetH,
                        VideoFrameRGBA& outFrame,
                        const std::string& ffmpegExe = "");

/// Generates a real proxy video file on disk without modifying the original source file.
bool generateVideoProxy(const std::string& srcPath,
                        const std::string& proxyOutPath,
                        uint32_t proxyWidth = 640,
                        uint32_t proxyHeight = 360,
                        const std::string& ffmpegExe = "");

/// Extracts the audio stream of an MP4/video file to a 32-bit float stereo WAV for verification/import.
bool extractAudioToWav(const std::string& videoPath,
                       const std::string& outWavPath,
                       uint32_t sampleRate = 48000,
                       const std::string& ffmpegExe = "");

/// Real Windows Media Foundation live camera capture (physical webcams, OBS Virtual Camera, SCRCPY).
/// On Linux/headless CI, reports unavailable cleanly without crashing.
class LiveCameraCapture {
public:
    LiveCameraCapture();
    ~LiveCameraCapture();

    LiveCameraCapture(const LiveCameraCapture&) = delete;
    LiveCameraCapture& operator=(const LiveCameraCapture&) = delete;

    bool open(const std::string& deviceSymbolicLink, uint32_t targetWidth = 1280, uint32_t targetHeight = 720);
    bool readFrame(VideoFrameRGBA& outFrame);
    void close();

    [[nodiscard]] bool isOpen() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace atlas::video
