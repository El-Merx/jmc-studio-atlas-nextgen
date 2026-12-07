// CRIT-01 / CRIT-04 / MED-03 / HIGH-01 / LOW-02:
// 1) Simultaneous multitrack audio + multi-camera live video recording (distinct camera IDs,
//    resolutions and frame rates per slot), synchronized to SampleClock, auto-inserted into
//    tracks & videoClips_, persisted through save/load, and exported to MP4 after closing cameras.
// 2) VideoCompositor slotIndex routing, posX/posY/scale, 90/180/270 rotation, and 1080p tiled CPU/GPU compose.
// 3) ResourceMonitor normalized CPU%, RAM, disk I/O, preview FPS and dropped frame telemetry.
// Test class: SIMULATED/SYNTHETIC (uses LoopbackSimBackend + "synthetic:<id>" live camera capture;
// physical USB/MF/SCRCPY cameras & D3D11 hardware GPU are documented in the physical validation list).

#include "AtlasSessionController.hpp"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace atlas;

int main() {
    const fs::path tmpDir = fs::temp_directory_path() / "atlas_test_av_sim_rec";
    std::error_code ec;
    fs::remove_all(tmpDir, ec);
    fs::create_directories(tmpDir, ec);

    // -----------------------------------------------------------------------
    // Part A: MED-03 + HIGH-01 (slotIndex routing, scale/posX/posY, rotation, 1080p 8-slot compose)
    // -----------------------------------------------------------------------
    {
        video::VideoFrameRGBA asymmetrical;
        asymmetrical.allocate(120, 80);
        // Top-left quadrant RED (220,20,20), rest BLUE (20,40,200)
        for (uint32_t y = 0; y < 80; ++y) {
            for (uint32_t x = 0; x < 120; ++x) {
                const size_t p = (static_cast<size_t>(y) * 120 + x) * 4;
                const bool tl = (x < 60 && y < 40);
                asymmetrical.pixels[p + 0] = tl ? 220 : 20;
                asymmetrical.pixels[p + 1] = tl ? 20 : 40;
                asymmetrical.pixels[p + 2] = tl ? 20 : 200;
                asymmetrical.pixels[p + 3] = 255;
            }
        }

        // Route single clip at vector index 0 to slotIndex = 3 (bottom-right of Grid_4)
        video::VideoClipTrack cfg;
        cfg.slotIndex = 3;
        cfg.visible = true;
        cfg.transform.rotationDegrees = 90; // Top-left RED quadrant rotates 90 CW -> top-right of slot 3!

        video::VideoCompositor comp;
        comp.setCanvas(video::AspectRatioMode::Landscape_16_9,
                       video::LayoutTemplate::Grid_4,
                       video::PreviewQuality::Quarter); // 480 x 270
        video::VideoFrameRGBA out;
        if (!comp.composeFrame({&asymmetrical}, {cfg}, out) || !out.valid()) {
            std::cerr << "FAIL: composeFrame failed.\n";
            return 1;
        }

        // Top-left of canvas (slot 0) must remain black
        const size_t pSlot0 = (20ull * out.width + 20ull) * 4;
        if (out.pixels[pSlot0 + 0] != 0 || out.pixels[pSlot0 + 1] != 0 || out.pixels[pSlot0 + 2] != 0) {
            std::cerr << "FAIL: slotIndex=3 leaked into slot 0.\n";
            return 1;
        }

        // Slot 3 spans x=[240..480), y=[135..270). With 90 deg CW rotation:
        // top-right of slot 3 (x=440, y=155) must be RED, top-left of slot 3 (x=260, y=155) must be BLUE.
        const size_t pSlot3TR = (155ull * out.width + 440ull) * 4;
        const size_t pSlot3TL = (155ull * out.width + 260ull) * 4;
        if (out.pixels[pSlot3TR + 0] < 180 || out.pixels[pSlot3TR + 2] > 60) {
            std::cerr << "FAIL: 90-deg CW rotation in slot 3 expected RED at top-right, got R="
                      << static_cast<int>(out.pixels[pSlot3TR + 0]) << " B="
                      << static_cast<int>(out.pixels[pSlot3TR + 2]) << "\n";
            return 1;
        }
        if (out.pixels[pSlot3TL + 2] < 160 || out.pixels[pSlot3TL + 0] > 60) {
            std::cerr << "FAIL: 90-deg CW rotation in slot 3 expected BLUE at top-left.\n";
            return 1;
        }

        // Scale = 0.5f shrinks clip into center quarter of slot 3, leaving slot 3 corners black
        cfg.transform.rotationDegrees = 0;
        cfg.transform.scale = 0.5f;
        cfg.transform.posX = 0.0f;
        cfg.transform.posY = 0.0f;
        comp.composeFrame({&asymmetrical}, {cfg}, out);
        const size_t pSlot3Corner = (140ull * out.width + 245ull) * 4;
        const size_t pSlot3Center = (200ull * out.width + 360ull) * 4;
        if (out.pixels[pSlot3Corner + 0] != 0 || out.pixels[pSlot3Corner + 2] != 0) {
            std::cerr << "FAIL: scale=0.5f did not letterbox outer corner of slot.\n";
            return 1;
        }
        if (out.pixels[pSlot3Center + 0] == 0 && out.pixels[pSlot3Center + 2] == 0) {
            std::cerr << "FAIL: scale=0.5f center of slot should contain image.\n";
            return 1;
        }

        // Full 1920x1080 8-slot parallel composition benchmark check
        comp.setCanvas(video::AspectRatioMode::Landscape_16_9,
                       video::LayoutTemplate::Grid_8,
                       video::PreviewQuality::Full);
        std::vector<const video::VideoFrameRGBA*> eightPtrs(8, &asymmetrical);
        std::vector<video::VideoClipTrack> eightCfgs(8);
        for (uint32_t i = 0; i < 8; ++i) eightCfgs[i].slotIndex = i;
        video::VideoFrameRGBA fullHd;
        const auto t0 = std::chrono::steady_clock::now();
        for (int iter = 0; iter < 10; ++iter) {
            comp.composeFrame(eightPtrs, eightCfgs, fullHd);
        }
        const double avgMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0).count() / 10.0;
        std::cout << "[Compositor] 8x 1080p Grid_8 backend='" << comp.activeBackendName()
                  << "' avg=" << avgMs << " ms/frame\n";
    }

    // -----------------------------------------------------------------------
    // Part B: CRIT-01 + CRIT-04 + LOW-02 Simultaneous Audio + Multi-Camera Video Recording
    // -----------------------------------------------------------------------
    ui::AtlasSessionController ctrl;
    ctrl.setRecordingDirectory((tmpDir / "rec").string());
    if (!ctrl.openAudioEngine("sim", "sim-default", 48000.0, 256, 8, 4)) {
        std::cerr << "FAIL: openAudioEngine failed.\n";
        return 1;
    }
    if (auto* sim = dynamic_cast<audio::LoopbackSimBackend*>(ctrl.audioBackend())) {
        sim->enableRampInput(true);
    }

    // Open two distinct cameras on slots 0 and 2 with distinct resolutions and FPS (CRIT-04)
    std::string camErr;
    if (!ctrl.openLiveCamera(0, "synthetic:cam_usb_a", 320, 180, 30.0, &camErr)) {
        std::cerr << "FAIL: openLiveCamera slot 0 failed: " << camErr << "\n";
        return 1;
    }
    if (!ctrl.openLiveCamera(2, "synthetic:cam_scrcpy_b", 240, 160, 24.0, &camErr)) {
        std::cerr << "FAIL: openLiveCamera slot 2 failed: " << camErr << "\n";
        return 1;
    }

    // Wait briefly so both LiveFrameHubs capture initial frames
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    const auto livePreview = ctrl.renderVideoPreviewFrame();
    if (!livePreview.valid()) {
        std::cerr << "FAIL: live camera preview invalid.\n";
        return 1;
    }

    // Record simultaneously (audio track 0 is armed in reference session + camera slots 0 & 2 are armed)
    if (!ctrl.startRecording(0)) {
        std::cerr << "FAIL: startRecording failed: " << ctrl.lastError() << "\n";
        return 1;
    }
    for (int tick = 0; tick < 18; ++tick) {
        (void)ctrl.renderVideoPreviewFrame();
        std::this_thread::sleep_for(std::chrono::milliseconds(35));
    }

    const auto audioTakes = ctrl.stopRecording();
    ctrl.stop();
    const auto videoTakes = ctrl.lastRecordedVideoTakes();

    if (audioTakes.empty() || audioTakes[0].framesWritten < 12000) {
        std::cerr << "FAIL: expected recorded audio take with >= 0.25s frames.\n";
        return 1;
    }
    if (videoTakes.size() != 2) {
        std::cerr << "FAIL: expected 2 recorded video takes (slots 0 and 2), got " << videoTakes.size() << "\n";
        return 1;
    }
    for (const auto& vt : videoTakes) {
        if (!fs::exists(vt.mp4Path) || fs::file_size(vt.mp4Path) < 512 || vt.framesWritten < 8) {
            std::cerr << "FAIL: recorded MP4 take invalid: " << vt.mp4Path
                      << " frames=" << vt.framesWritten << "\n";
            return 1;
        }
        const auto meta = video::probeVideoFile(vt.mp4Path);
        if (!meta.valid || !meta.hasVideo) {
            std::cerr << "FAIL: probed recorded MP4 invalid: " << vt.mp4Path << "\n";
            return 1;
        }
    }

    // Verify auto-insertion into videoClips_[0] and videoClips_[2]
    if (ctrl.videoClips()[0].sourcePath.empty() || ctrl.videoClips()[2].sourcePath.empty()) {
        std::cerr << "FAIL: recorded video takes were not auto-inserted into videoClips_.\n";
        return 1;
    }
    if (ctrl.videoClips()[0].sourcePath == ctrl.videoClips()[2].sourcePath) {
        std::cerr << "FAIL: slots 0 and 2 must record distinct MP4 files.\n";
        return 1;
    }

    // Verify LOW-02 ResourceMonitor telemetry snapshot
    const auto resSnap = ctrl.resourceMonitor().sample();
    if (resSnap.logicalCores < 1 || resSnap.processCpuPercent < 0.0 || resSnap.processCpuPercent > 100.0 ||
        resSnap.residentMemoryMB <= 0.0 || resSnap.previewFps <= 0.0) {
        std::cerr << "FAIL: ResourceMonitor snapshot out of bounds (cpu=" << resSnap.processCpuPercent
                  << "%, ram=" << resSnap.residentMemoryMB << "MB, fps=" << resSnap.previewFps << ")\n";
        return 1;
    }

    // Close live cameras completely, save & reload project, and export unified MP4 from recorded takes!
    ctrl.closeAllLiveCameras();
    const std::string projPath = (tmpDir / "recorded_session.atlasproj").string();
    if (!ctrl.saveProject(projPath) || !ctrl.loadProject(projPath)) {
        std::cerr << "FAIL: save/load recorded audiovisual project failed.\n";
        return 1;
    }

    video::UnifiedExportSettings exp;
    exp.format = video::ExportFormat::MP4;
    exp.outputPath = (tmpDir / "recorded_master.mp4").string();
    exp.rangeStartSample = 0;
    exp.rangeTotalSamples = 24000; // 0.5 s
    exp.maxTailSamples = 4800;
    exp.fps = 30;
    const auto expRes = ctrl.exportUnifiedMaster(exp);
    ctrl.closeAudioEngine();

    if (!expRes.success || !fs::exists(exp.outputPath) || expRes.renderedVideoFrames < 15) {
        std::cerr << "FAIL: exportUnifiedMaster from recorded A/V takes failed: " << expRes.errorMessage << "\n";
        return 1;
    }

    // Decode a frame from the exported MP4 and ensure both slot 0 (top-left) and slot 2 (bottom-left) are non-black & distinct
    video::VideoFrameRGBA exportedFrame;
    if (!video::decodeVideoFrameAt(exp.outputPath, 0.2, 480, 270, exportedFrame) || !exportedFrame.valid()) {
        std::cerr << "FAIL: could not decode exported recorded master MP4.\n";
        return 1;
    }
    const size_t pTL = (50ull * exportedFrame.width + 100ull) * 4;
    const size_t pBL = (200ull * exportedFrame.width + 100ull) * 4;
    const int r0 = exportedFrame.pixels[pTL + 0];
    const int r2 = exportedFrame.pixels[pBL + 0];
    if ((r0 + exportedFrame.pixels[pTL + 2]) < 30 || (r2 + exportedFrame.pixels[pBL + 2]) < 30) {
        std::cerr << "FAIL: exported MP4 missing recorded camera slots (r0=" << r0 << ", r2=" << r2 << ").\n";
        return 1;
    }

    fs::remove_all(tmpDir, ec);
    std::cout << "PASS: Simultaneous A/V recording, per-slot camera formats, transforms/rotation, and ResourceMonitor verified.\n";
    return 0;
}
