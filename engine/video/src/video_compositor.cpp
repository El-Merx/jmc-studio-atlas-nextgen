#include "atlas/video/video_compositor.hpp"

#include <algorithm>
#include <cmath>

namespace atlas::video {

std::vector<SlotRect> computeLayoutSlots(LayoutTemplate tpl, AspectRatioMode aspect) {
    const uint32_t n = static_cast<uint32_t>(tpl);
    std::vector<SlotRect> slots;
    slots.reserve(n);

    if (n == 1) {
        slots.push_back({0.0f, 0.0f, 1.0f, 1.0f});
        return slots;
    }

    if (aspect == AspectRatioMode::Landscape_16_9) {
        switch (tpl) {
            case LayoutTemplate::Grid_2:
                slots = {{0.0f, 0.0f, 0.5f, 1.0f}, {0.5f, 0.0f, 0.5f, 1.0f}};
                break;
            case LayoutTemplate::Grid_3:
                slots = {{0.0f, 0.0f, 0.5f, 0.5f}, {0.5f, 0.0f, 0.5f, 0.5f}, {0.25f, 0.5f, 0.5f, 0.5f}};
                break;
            case LayoutTemplate::Grid_4:
                slots = {{0.0f, 0.0f, 0.5f, 0.5f}, {0.5f, 0.0f, 0.5f, 0.5f},
                         {0.0f, 0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f, 0.5f}};
                break;
            case LayoutTemplate::Grid_5:
                slots = {{0.0f, 0.0f, 1.0f / 3.0f, 0.5f}, {1.0f / 3.0f, 0.0f, 1.0f / 3.0f, 0.5f},
                         {2.0f / 3.0f, 0.0f, 1.0f / 3.0f, 0.5f},
                         {0.0f, 0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f, 0.5f}};
                break;
            case LayoutTemplate::Grid_6:
                for (int r = 0; r < 2; ++r)
                    for (int c = 0; c < 3; ++c)
                        slots.push_back({c / 3.0f, r * 0.5f, 1.0f / 3.0f, 0.5f});
                break;
            case LayoutTemplate::Grid_8:
                for (int r = 0; r < 2; ++r)
                    for (int c = 0; c < 4; ++c)
                        slots.push_back({c * 0.25f, r * 0.5f, 0.25f, 0.5f});
                break;
            default:
                slots.push_back({0.0f, 0.0f, 1.0f, 1.0f});
                break;
        }
    } else {
        // Vertical 9:16 layouts (stacked / 2-column vertical grids)
        switch (tpl) {
            case LayoutTemplate::Grid_2:
                slots = {{0.0f, 0.0f, 1.0f, 0.5f}, {0.0f, 0.5f, 1.0f, 0.5f}};
                break;
            case LayoutTemplate::Grid_3:
                for (int r = 0; r < 3; ++r) slots.push_back({0.0f, r / 3.0f, 1.0f, 1.0f / 3.0f});
                break;
            case LayoutTemplate::Grid_4:
                for (int r = 0; r < 2; ++r)
                    for (int c = 0; c < 2; ++c)
                        slots.push_back({c * 0.5f, r * 0.5f, 0.5f, 0.5f});
                break;
            case LayoutTemplate::Grid_5:
                slots = {{0.0f, 0.0f, 0.5f, 1.0f / 3.0f}, {0.5f, 0.0f, 0.5f, 1.0f / 3.0f},
                         {0.0f, 1.0f / 3.0f, 0.5f, 1.0f / 3.0f}, {0.5f, 1.0f / 3.0f, 0.5f, 1.0f / 3.0f},
                         {0.0f, 2.0f / 3.0f, 1.0f, 1.0f / 3.0f}};
                break;
            case LayoutTemplate::Grid_6:
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 2; ++c)
                        slots.push_back({c * 0.5f, r / 3.0f, 0.5f, 1.0f / 3.0f});
                break;
            case LayoutTemplate::Grid_8:
                for (int r = 0; r < 4; ++r)
                    for (int c = 0; c < 2; ++c)
                        slots.push_back({c * 0.5f, r * 0.25f, 0.5f, 0.25f});
                break;
            default:
                slots.push_back({0.0f, 0.0f, 1.0f, 1.0f});
                break;
        }
    }

    return slots;
}

double mapAudioClockToVideoSeconds(SamplePos audioSamplePos,
                                   SampleRate audioSampleRate,
                                   const VideoClipTrack& clip) noexcept {
    if (audioSampleRate <= 0.0) return 0.0;
    const double masterSec = static_cast<double>(audioSamplePos) / audioSampleRate;
    const double localSec = masterSec - clip.timelineStartSec;
    const double driftScale = 1.0 + (clip.calibration.driftPpm * 1e-6);
    return localSec * driftScale + (clip.calibration.offsetMs * 0.001);
}

void VideoCompositor::setCanvas(AspectRatioMode aspect, LayoutTemplate tpl, PreviewQuality preview) {
    aspect_ = aspect;
    layout_ = tpl;
    preview_ = preview;
}

uint32_t VideoCompositor::outputWidth() const noexcept {
    const uint32_t base = (aspect_ == AspectRatioMode::Landscape_16_9) ? 1920u : 1080u;
    return std::max<uint32_t>(64u, base / static_cast<uint32_t>(preview_));
}

uint32_t VideoCompositor::outputHeight() const noexcept {
    const uint32_t base = (aspect_ == AspectRatioMode::Landscape_16_9) ? 1080u : 1920u;
    return std::max<uint32_t>(64u, base / static_cast<uint32_t>(preview_));
}

bool VideoCompositor::composeFrame(const std::vector<const VideoFrameRGBA*>& slotFrames,
                                   const std::vector<VideoClipTrack>& clipConfigs,
                                   VideoFrameRGBA& dstFrame) const {
    const uint32_t dstW = outputWidth();
    const uint32_t dstH = outputHeight();
    if (dstFrame.width != dstW || dstFrame.height != dstH) {
        dstFrame.allocate(dstW, dstH);
    } else {
        std::fill(dstFrame.pixels.begin(), dstFrame.pixels.end(), 0u);
    }

    const auto slots = computeLayoutSlots(layout_, aspect_);
    const size_t count = std::min({slots.size(), slotFrames.size(), kMaxSimultaneousTakes});

    for (size_t s = 0; s < count; ++s) {
        const VideoFrameRGBA* src = slotFrames[s];
        if (!src || !src->valid()) continue;

        const ColorCorrectionParams color = (s < clipConfigs.size()) ? clipConfigs[s].color : ColorCorrectionParams{};
        const ClipTransform xform = (s < clipConfigs.size()) ? clipConfigs[s].transform : ClipTransform{};
        if (s < clipConfigs.size() && !clipConfigs[s].visible) continue;

        const uint32_t x0 = static_cast<uint32_t>(std::clamp(slots[s].x, 0.0f, 1.0f) * dstW);
        const uint32_t y0 = static_cast<uint32_t>(std::clamp(slots[s].y, 0.0f, 1.0f) * dstH);
        const uint32_t x1 = std::min(dstW, static_cast<uint32_t>((slots[s].x + slots[s].width) * dstW));
        const uint32_t y1 = std::min(dstH, static_cast<uint32_t>((slots[s].y + slots[s].height) * dstH));
        if (x1 <= x0 || y1 <= y0) continue;

        const float expMul = std::pow(2.0f, std::clamp(color.exposure, -2.0f, 2.0f));
        const float contrast = std::clamp(color.contrast, 0.0f, 2.0f);
        const float sat = std::clamp(color.saturation, 0.0f, 2.0f);
        const float temp = std::clamp(color.temperature, -1.0f, 1.0f);
        const float bright = std::clamp(color.brightness, -0.5f, 0.5f);

        const float cropU0 = std::clamp(xform.cropLeft, 0.0f, 0.45f);
        const float cropU1 = std::clamp(1.0f - xform.cropRight, cropU0 + 0.05f, 1.0f);
        const float cropV0 = std::clamp(xform.cropTop, 0.0f, 0.45f);
        const float cropV1 = std::clamp(1.0f - xform.cropBottom, cropV0 + 0.05f, 1.0f);

        const float invW = 1.0f / static_cast<float>(x1 - x0);
        const float invH = 1.0f / static_cast<float>(y1 - y0);

        for (uint32_t y = y0; y < y1; ++y) {
            const float vNorm = (static_cast<float>(y - y0) * invH);
            const float vSrc = std::clamp(cropV0 + vNorm * (cropV1 - cropV0), 0.0f, 0.9999f);
            const uint32_t sy = static_cast<uint32_t>(vSrc * src->height);

            for (uint32_t x = x0; x < x1; ++x) {
                const float uNorm = (static_cast<float>(x - x0) * invW);
                const float uSrc = std::clamp(cropU0 + uNorm * (cropU1 - cropU0), 0.0f, 0.9999f);
                const uint32_t sx = static_cast<uint32_t>(uSrc * src->width);

                const size_t si = (static_cast<size_t>(sy) * src->width + sx) * 4;
                float r = static_cast<float>(src->pixels[si + 0]) / 255.0f;
                float g = static_cast<float>(src->pixels[si + 1]) / 255.0f;
                float b = static_cast<float>(src->pixels[si + 2]) / 255.0f;

                // Exposure + Brightness + Contrast
                r = ((r * expMul + bright) - 0.5f) * contrast + 0.5f;
                g = ((g * expMul + bright) - 0.5f) * contrast + 0.5f;
                b = ((b * expMul + bright) - 0.5f) * contrast + 0.5f;

                // Temperature
                r += temp * 0.08f;
                b -= temp * 0.08f;

                // Saturation
                const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                r = luma + (r - luma) * sat;
                g = luma + (g - luma) * sat;
                b = luma + (b - luma) * sat;

                const size_t di = (static_cast<size_t>(y) * dstW + x) * 4;
                dstFrame.pixels[di + 0] = static_cast<uint8_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f);
                dstFrame.pixels[di + 1] = static_cast<uint8_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f);
                dstFrame.pixels[di + 2] = static_cast<uint8_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f);
                dstFrame.pixels[di + 3] = 255u;
            }
        }
    }

    return true;
}

} // namespace atlas::video
