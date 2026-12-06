#include "atlas/video/video_capture_and_gpu.hpp"
#include "atlas/video/video_compositor.hpp"

#include <cmath>
#include <iostream>
#include <vector>

int main() {
    using namespace atlas::video;

    // 1) Verify all 7 grid templates (1, 2, 3, 4, 5, 6, 8) in BOTH 16:9 and 9:16
    const std::vector<LayoutTemplate> templates = {
        LayoutTemplate::Grid_1, LayoutTemplate::Grid_2, LayoutTemplate::Grid_3,
        LayoutTemplate::Grid_4, LayoutTemplate::Grid_5, LayoutTemplate::Grid_6, LayoutTemplate::Grid_8
    };
    for (auto aspect : {AspectRatioMode::Landscape_16_9, AspectRatioMode::Portrait_9_16}) {
        for (auto tpl : templates) {
            const auto slots = computeLayoutSlots(tpl, aspect);
            if (slots.size() != static_cast<size_t>(tpl)) {
                std::cerr << "FAIL: Slot count mismatch for template " << static_cast<uint32_t>(tpl) << "\n";
                return 1;
            }
        }
    }

    // 2) Verify A/V master-clock sync with static offset (+25 ms) and temporal drift (+100 ppm)
    VideoClipTrack clip;
    clip.timelineStartSec = 1.0;
    clip.calibration.offsetMs = 25.0;
    clip.calibration.driftPpm = 100.0;
    // At audio sample 480000 (10.0s @ 48 kHz) -> local 9.0s * (1 + 0.0001) + 0.025 = 9.0259s
    const double mapped = mapAudioClockToVideoSeconds(480000, 48000.0, clip);
    if (std::fabs(mapped - 9.0259) > 1e-6) {
        std::cerr << "FAIL: A/V sync drift mapping mismatch: got " << mapped << "\n";
        return 1;
    }

    // 3) Verify 8-take composition with per-clip color correction and adaptive proxy preview
    std::vector<VideoFrameRGBA> sources(8);
    std::vector<const VideoFrameRGBA*> srcPtrs;
    std::vector<VideoClipTrack> configs(8);
    for (int i = 0; i < 8; ++i) {
        sources[i].allocate(160, 90);
        for (size_t p = 0; p < sources[i].pixels.size(); p += 4) {
            sources[i].pixels[p + 0] = static_cast<uint8_t>(30 * (i + 1));
            sources[i].pixels[p + 1] = 80;
            sources[i].pixels[p + 2] = 120;
            sources[i].pixels[p + 3] = 255;
        }
        srcPtrs.push_back(&sources[i]);
        configs[i].slotIndex = static_cast<uint32_t>(i);
        configs[i].color.exposure = (i == 0) ? 1.0f : 0.0f; // Brighten slot 0 only
    }

    VideoCompositor comp;
    comp.setCanvas(AspectRatioMode::Landscape_16_9, LayoutTemplate::Grid_8, PreviewQuality::Quarter);
    if (comp.outputWidth() != 480 || comp.outputHeight() != 270) {
        std::cerr << "FAIL: Quarter proxy resolution mismatch.\n";
        return 1;
    }

    VideoFrameRGBA outProxy;
    if (!comp.composeFrame(srcPtrs, configs, outProxy) || !outProxy.valid()) {
        std::cerr << "FAIL: 8-take composition failed.\n";
        return 1;
    }

    // Check slot 0 (top-left pixel) was brightened by +1 EV exposure relative to original R=30 -> ~60
    const uint8_t r0 = outProxy.pixels[0];
    if (r0 < 50 || r0 > 70) {
        std::cerr << "FAIL: Per-clip color correction exposure mismatch (got R=" << static_cast<int>(r0) << ")\n";
        return 1;
    }

    // 4) Verify hardware capability detection executes cleanly
    const auto caps = detectHardwareCapabilities();
    if (caps.cpuLogicalCores == 0 || caps.preferredVideoEncoder.empty()) {
        std::cerr << "FAIL: Hardware capability detection returned invalid result.\n";
        return 1;
    }

    std::cout << "PASS: VideoCompositor (1-8 grids in 16:9/9:16, 8-take compose, per-clip color, proxy, A/V drift sync) "
              << "and HW detector (cores=" << caps.cpuLogicalCores
              << ", RAM=" << caps.totalSystemRamMB << " MB, enc=" << caps.preferredVideoEncoder << ") verified.\n";
    return 0;
}
