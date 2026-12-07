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

/// Resolves a bundled multimedia binary (kept only for external test helpers; runtime uses libav C API).
[[nodiscard]] std::string resolveBundledToolPath(const std::string& toolName);

/// Probes a real video/audio file in-process via libavformat.
[[nodiscard]] VideoFileMetadata probeVideoFile(const std::string& filePath,
                                               const std::string& ffprobeExe = "");

/// Decodes a single real RGBA frame from `filePath` at `timestampSec` scaled to (targetW x targetH)
/// using a pooled persistent libav decoder (zero subprocesses, zero temporary files).
bool decodeVideoFrameAt(const std::string& filePath,
                        double timestampSec,
                        uint32_t targetW,
                        uint32_t targetH,
                        VideoFrameRGBA& outFrame,
                        const std::string& ffmpegExe = "");

/// Generates a real proxy video file on disk in-process without modifying the original source file.
bool generateVideoProxy(const std::string& srcPath,
                        const std::string& proxyOutPath,
                        uint32_t proxyWidth = 640,
                        uint32_t proxyHeight = 360,
                        const std::string& ffmpegExe = "");

/// Extracts the audio stream of an MP4/video file to a 32-bit float stereo WAV in-process via libav/swresample.
bool extractAudioToWav(const std::string& videoPath,
                       const std::string& outWavPath,
                       uint32_t sampleRate = 48000,
                       const std::string& ffmpegExe = "");

/// Live video capture supporting:
/// 1) Windows Media Foundation cameras & OBS Virtual Camera (negotiating native size/FPS, RGB32/NV12/YUY2 + IMF2DBuffer stride).
/// 2) Win32 window capture (`"hwnd:<hex>"`) for direct SCRCPY window capture without virtual-cam drivers.
/// 3) Deterministic synthetic test cameras (`"synthetic:<name>"`) for automated cross-platform CI verification.
class LiveCameraCapture {
public:
    LiveCameraCapture();
    ~LiveCameraCapture();

    LiveCameraCapture(const LiveCameraCapture&) = delete;
    LiveCameraCapture& operator=(const LiveCameraCapture&) = delete;

    bool open(const std::string& deviceSymbolicLink,
              uint32_t targetWidth = 1280,
              uint32_t targetHeight = 720,
              double targetFps = 30.0);
    bool readFrame(VideoFrameRGBA& outFrame);
    void close();

    [[nodiscard]] bool isOpen() const noexcept;
    [[nodiscard]] bool isDeviceLost() const noexcept;
    [[nodiscard]] uint32_t actualWidth() const noexcept;
    [[nodiscard]] uint32_t actualHeight() const noexcept;
    [[nodiscard]] double actualFps() const noexcept;
    [[nodiscard]] const std::string& deviceId() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace atlas::video
