#pragma once

#include "atlas/core/types.hpp"
#include "atlas/video/video_types.hpp"

#include <string>
#include <vector>

namespace atlas::video {

/// Computes normalized [0..1] slot rectangles for 1, 2, 3, 4, 5, 6, and 8 tile templates
/// in both 16:9 (landscape) and 9:16 (portrait) formats.
[[nodiscard]] std::vector<SlotRect> computeLayoutSlots(LayoutTemplate tpl, AspectRatioMode aspect);

/// Maps Master Audio SampleClock position -> calibrated source timestamp (seconds)
/// for a specific video take, correcting static offset (ms) and temporal drift (ppm).
[[nodiscard]] double mapAudioClockToVideoSeconds(SamplePos audioSamplePos,
                                                 SampleRate audioSampleRate,
                                                 const VideoClipTrack& clip) noexcept;

/// Multi-track (up to 8 takes) compositor with per-clip crop/scale/position/rotation and color correction.
/// Uses Direct3D 11 + single-pass HLSL shader on Windows hardware GPUs when available, with an
/// identical multithreaded tiled CPU compositor fallback for headless CI and Linux.
class VideoCompositor {
public:
    static constexpr size_t kMaxSimultaneousTakes = 8;

    void setCanvas(AspectRatioMode aspect, LayoutTemplate tpl, PreviewQuality preview = PreviewQuality::Full);
    void setGpuAccelerationEnabled(bool enabled) noexcept { allowGpu_ = enabled; }

    [[nodiscard]] uint32_t outputWidth() const noexcept;
    [[nodiscard]] uint32_t outputHeight() const noexcept;
    [[nodiscard]] AspectRatioMode aspect() const noexcept { return aspect_; }
    [[nodiscard]] LayoutTemplate layout() const noexcept { return layout_; }
    [[nodiscard]] PreviewQuality previewQuality() const noexcept { return preview_; }
    [[nodiscard]] bool isGpuAccelerated() const noexcept;
    [[nodiscard]] std::string activeBackendName() const;

    /// Composes up to 8 source frames into `dstFrame` using the active template,
    /// `clip.slotIndex` routing, per-clip transforms (`posX/posY/scale/crop/rotationDegrees`),
    /// and per-clip color correction.
    bool composeFrame(const std::vector<const VideoFrameRGBA*>& slotFrames,
                      const std::vector<VideoClipTrack>& clipConfigs,
                      VideoFrameRGBA& dstFrame) const;

private:
    AspectRatioMode aspect_{AspectRatioMode::Landscape_16_9};
    LayoutTemplate layout_{LayoutTemplate::Grid_4};
    PreviewQuality preview_{PreviewQuality::Full};
    bool allowGpu_{true};
};

} // namespace atlas::video
