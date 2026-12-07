#pragma once
// Live video capture pump + audiovisual take recorder (audit CRIT-01 / CRIT-04).
// LiveFrameHub: one thread per camera continuously reads the device (blocking reads stay off the UI
// thread) and publishes the newest frame. VideoTakeRecorder: samples hubs on a constant-FPS grid
// driven by the AUDIO clock (so video PTS follows audio time) and encodes in-process via libav.
#include "atlas/video/video_types.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace atlas::video {

class LiveFrameHub {
public:
    using Reader = std::function<bool(VideoFrameRGBA&)>;
    LiveFrameHub() = default;
    ~LiveFrameHub() { stop(); }
    LiveFrameHub(const LiveFrameHub&) = delete;
    LiveFrameHub& operator=(const LiveFrameHub&) = delete;

    void start(Reader reader);
    void stop();
    /// Copies the newest frame; returns false when none yet. `seq` increases with each new frame.
    bool latest(VideoFrameRGBA& out, uint64_t* seq = nullptr);
    [[nodiscard]] uint64_t framesCaptured() const noexcept { return seq_.load(); }
    [[nodiscard]] bool deviceLost() const noexcept { return lost_.load(); }

private:
    std::thread th_;
    std::atomic<bool> run_{false};
    std::atomic<bool> lost_{false};
    std::atomic<uint64_t> seq_{0};
    std::mutex mu_;
    VideoFrameRGBA frame_;
};

struct VideoTakeStats {
    bool ok{false};
    uint64_t framesWritten{0};
    uint64_t duplicatedFrames{0}; // grid ticks where no new camera frame had arrived (frame repeated)
    uint64_t droppedFrames{0};    // camera frames skipped because the grid was slower than the device
    double durationSec{0.0};
    std::string encoder;
    std::string error;
};

class VideoTakeRecorder {
public:
    VideoTakeRecorder();
    ~VideoTakeRecorder();
    VideoTakeRecorder(const VideoTakeRecorder&) = delete;
    VideoTakeRecorder& operator=(const VideoTakeRecorder&) = delete;

    /// `clockSeconds` returns the audio-driven time (seconds) elapsed since the take began.
    bool start(const std::string& mp4Path, uint32_t width, uint32_t height, uint32_t fps,
               LiveFrameHub* hub, std::function<double()> clockSeconds,
               uint32_t bitrate = 8000000, const std::string& preferredEncoder = "");
    VideoTakeStats stop();
    [[nodiscard]] bool isRecording() const noexcept { return run_.load(); }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> run_{false};
};

} // namespace atlas::video
