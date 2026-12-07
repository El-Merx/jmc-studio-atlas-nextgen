#pragma once

#include "atlas/core/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace atlas::video {

enum class AspectRatioMode : uint32_t {
    Landscape_16_9 = 0, // 1920 x 1080
    Portrait_9_16 = 1   // 1080 x 1920
};

enum class LayoutTemplate : uint32_t {
    Grid_1 = 1,
    Grid_2 = 2,
    Grid_3 = 3,
    Grid_4 = 4,
    Grid_5 = 5,
    Grid_6 = 6,
    Grid_8 = 8
};

enum class PreviewQuality : uint32_t {
    Full = 1,    // 100% resolution
    Half = 2,    // 50% proxy
    Quarter = 4  // 25% proxy
};

struct SlotRect {
    float x{0.0f};
    float y{0.0f};
    float width{1.0f};
    float height{1.0f};
};

struct ColorCorrectionParams {
    float exposure{0.0f};    // -2.0 .. +2.0 EV
    float contrast{1.0f};    // 0.0 .. 2.0
    float saturation{1.0f};  // 0.0 .. 2.0
    float temperature{0.0f}; // -1.0 (cool) .. +1.0 (warm)
    float brightness{0.0f};  // -0.5 .. +0.5
};

struct ClipTransform {
    float cropLeft{0.0f};
    float cropRight{0.0f};
    float cropTop{0.0f};
    float cropBottom{0.0f};
    float posX{0.0f};
    float posY{0.0f};
    float scale{1.0f};
    int rotationDegrees{0}; // 0, 90, 180, 270 clockwise
};

/// Per-device and per-take A/V synchronization & temporal drift calibration.
struct VideoCalibration {
    double offsetMs{0.0};   // Static A/V delay offset in ms (calibrated via clap/impulse)
    double driftPpm{0.0};   // Clock drift in parts-per-million relative to Master Audio Clock
};

struct VideoFrameRGBA {
    uint32_t width{0};
    uint32_t height{0};
    double ptsSeconds{0.0};
    std::vector<uint8_t> pixels; // width * height * 4 (RGBA8)

    void allocate(uint32_t w, uint32_t h) {
        width = w;
        height = h;
        pixels.assign(static_cast<size_t>(w) * h * 4, 0u);
    }

    [[nodiscard]] bool valid() const noexcept {
        return width > 0 && height > 0 && pixels.size() == static_cast<size_t>(width) * height * 4;
    }
};

struct VideoClipTrack {
    std::string name;
    std::string sourcePath;
    std::string proxyPath;
    uint32_t slotIndex{0}; // 0..7
    double timelineStartSec{0.0};
    double durationSec{0.0};
    double sourceFps{30.0};
    ClipTransform transform;
    ColorCorrectionParams color;
    VideoCalibration calibration;
    bool visible{true};
};

} // namespace atlas::video
