#pragma once
// Persistent in-process video decoder (libavformat/libavcodec/libswscale, dynamically linked LGPL).
// One instance == one open demuxer + codec context for the whole lifetime of a clip. It never
// spawns processes and only seeks on timeline jumps (audit CRIT-02 / HIGH-01 / MED-03).
#include "atlas/video/video_types.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace atlas::video {

struct DecoderStats {
    uint64_t decodedFrames{0};   // frames converted to RGBA and published
    uint64_t droppedFrames{0};   // frames skipped because playback was behind the clock
    uint64_t seeks{0};           // number of real container seeks
    bool hwAccel{false};         // true when a hardware decoder (D3D11VA) is actually in use
    std::string codec;
    uint32_t sourceWidth{0};
    uint32_t sourceHeight{0};
    double fps{0.0};
    double durationSec{0.0};
    int rotationDegrees{0};
};

class PersistentVideoDecoder {
public:
    PersistentVideoDecoder();
    ~PersistentVideoDecoder();
    PersistentVideoDecoder(const PersistentVideoDecoder&) = delete;
    PersistentVideoDecoder& operator=(const PersistentVideoDecoder&) = delete;

    /// Opens `path` and prepares RGBA output at outW x outH (display orientation, rotation applied).
    bool open(const std::string& path, uint32_t outW, uint32_t outH, bool allowHwAccel = true);
    void close();
    [[nodiscard]] bool isOpen() const noexcept;

    /// Changes the output resolution (cheap: only the scaler is rebuilt).
    void setOutputSize(uint32_t outW, uint32_t outH);

    /// Synchronous, deterministic decode of the frame displayed at `timeSec` (last frame with
    /// pts <= timeSec). Sequential calls with increasing time never seek. Used by export/tests.
    bool decodeAt(double timeSec, VideoFrameRGBA& out);

    /// Asynchronous mode for live preview: a worker thread decodes ahead of the requested time
    /// into a bounded cache (8 frames). `requestTime` is lock-free; `latestFrame` never blocks on I/O.
    void startAsync();
    void stopAsync();
    void requestTime(double timeSec) noexcept;
    bool latestFrame(double timeSec, VideoFrameRGBA& out);

    [[nodiscard]] DecoderStats stats() const;
    [[nodiscard]] const std::string& lastError() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace atlas::video
