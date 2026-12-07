#include "AtlasSessionController.hpp"
#include "atlas/core/wav_reader.hpp"
#include "atlas/core/wav_writer.hpp"
#include "atlas/video/av_mp4_writer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <numeric>
#include <vector>

namespace fs = std::filesystem;

static bool create1080pMp4(const std::string& path, uint32_t slotIdx, int frames = 15) {
    atlas::video::AvMp4Writer wr;
    atlas::video::AvMp4Config cfg;
    cfg.path = path;
    cfg.width = 1920;
    cfg.height = 1080;
    cfg.fps = 30;
    cfg.audioChannels = 0;
    cfg.videoBitrate = 6000000;
    if (!wr.open(cfg)) return false;

    std::vector<uint8_t> rgba(1920u * 1080u * 4u, 255u);
    const uint8_t baseR = static_cast<uint8_t>(40 + slotIdx * 28);
    const uint8_t baseG = static_cast<uint8_t>(220 - slotIdx * 22);
    const uint8_t baseB = static_cast<uint8_t>(80 + (slotIdx % 4) * 45);

    for (int f = 0; f < frames; ++f) {
        // Fill solid color + moving bright vertical stripe so decoded frames visibly change
        for (size_t i = 0; i < rgba.size(); i += 4) {
            rgba[i + 0] = baseR;
            rgba[i + 1] = baseG;
            rgba[i + 2] = baseB;
            rgba[i + 3] = 255;
        }
        const uint32_t bx = (static_cast<uint32_t>(f) * 80u + slotIdx * 120u) % (1920u - 64u);
        for (uint32_t y = 0; y < 1080; ++y) {
            for (uint32_t x = bx; x < bx + 64; ++x) {
                const size_t idx = (static_cast<size_t>(y) * 1920u + x) * 4u;
                rgba[idx + 0] = 250; rgba[idx + 1] = 250; rgba[idx + 2] = 250;
            }
        }
        if (!wr.writeVideoRGBA(rgba.data())) return false;
    }
    return wr.close();
}

static bool writeStemWav(const std::string& path, double freqHz, uint32_t sr, size_t frames) {
    atlas::core::WavWriter w;
    if (!w.open(path, sr, 2)) return false;
    std::vector<float> buf(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
        const float s = 0.25f * std::sin(2.0f * 3.14159265f * static_cast<float>(freqHz) * static_cast<float>(i) / static_cast<float>(sr));
        buf[i * 2] = s;
        buf[i * 2 + 1] = s;
    }
    w.writeInterleavedFloat(buf.data(), frames);
    w.close();
    return true;
}

int main() {
    using namespace atlas;

    const fs::path workDir = fs::temp_directory_path() / "atlas_ref_8vid_1080p_e2e";
    std::error_code ec;
    fs::remove_all(workDir, ec);
    fs::create_directories(workDir, ec);

    // -------------------------------------------------------------------------
    // 1. Generate 8 REAL 1080p (1920x1080) MP4 video sources + 1 audio stem WAV
    // -------------------------------------------------------------------------
    std::vector<std::string> vidPaths(8);
    for (uint32_t s = 0; s < 8; ++s) {
        vidPaths[s] = (workDir / ("src_1080p_cam" + std::to_string(s + 1) + ".mp4")).string();
        if (!create1080pMp4(vidPaths[s], s, 12)) {
            std::cerr << "[FAIL] Could not create 1080p MP4 for slot " << s << "\n";
            return 1;
        }
    }
    const std::string stemWav = (workDir / "stem_backing.wav").string();
    if (!writeStemWav(stemWav, 220.0, 48000, 48000)) {
        std::cerr << "[FAIL] Could not create stem WAV\n";
        return 2;
    }

    // -------------------------------------------------------------------------
    // 2. Build Complete Reference Production Session:
    //    - 8 real 1080p video clips (Grid_8)
    //    - Imported WAV stem on Backing Track
    //    - Built-in VSTi + External VST3 VSTi (AtlasRefSynth)
    //    - External VST3 FX (AtlasRefGainDelay + Dual-Component AtlasRefDualMasteringPro)
    //    - All 7 JMC SIGNAL FX active + Volume/Pan automation + Aux Reverb + Cue Bus + Master Limiter
    // -------------------------------------------------------------------------
    ui::AtlasSessionController ctrl;
    std::string err;
    for (uint32_t s = 0; s < 8; ++s) {
        if (!ctrl.importVideoClip(s, vidPaths[s], false, &err)) {
            std::cerr << "[FAIL] importVideoClip(" << s << ") failed: " << err << "\n";
            return 3;
        }
    }
    if (!ctrl.importAudioFileToTrack(3, stemWav, 0, &err)) {
        std::cerr << "[FAIL] importAudioFileToTrack(stem) failed: " << err << "\n";
        return 4;
    }

    const std::string refBundle = ATLAS_REF_VST3_BUNDLE_PATH;
    if (!ctrl.loadVst3Instrument(1, refBundle, "41544C5353594E544856535433303032", &err) ||
        !ctrl.insertVst3Effect(0, refBundle, "41544C534741494E44454C4159303031", &err) ||
        !ctrl.insertVst3Effect(1, refBundle, "41544C534455414C4D53545230303033", &err)) {
        std::cerr << "[FAIL] VST3 reference plugin loading failed: " << err << "\n";
        return 5;
    }

    // Activate all 7 JMC SIGNAL FX on Track 0 + automation + Cue Bus
    {
        auto guard = ctrl.graph().beginStructuralMutation();
        auto& t0 = ctrl.graph().track(0);
        for (auto& fx : t0.inserts) if (fx) fx->setBypassed(false);
        t0.volumeAutomation.addPoint(0, 0.75f, graph::AutomationCurve::Linear);
        t0.volumeAutomation.addPoint(48000, 1.0f, graph::AutomationCurve::Linear);
        t0.panAutomation.addPoint(0, -0.25f, graph::AutomationCurve::Linear);
        t0.panAutomation.addPoint(48000, 0.25f, graph::AutomationCurve::Linear);
    }
    ctrl.addBus("Cue Out 3-4", false, 2);
    ctrl.setVideoSettings(video::AspectRatioMode::Landscape_16_9,
                          video::LayoutTemplate::Grid_8,
                          video::PreviewQuality::Quarter);

    // -------------------------------------------------------------------------
    // 3. Save & Reopen JSON v2 Project Parity
    // -------------------------------------------------------------------------
    const std::string projPath = (workDir / "reference_8vid_session.atlasproj").string();
    if (!ctrl.saveProject(projPath) || !ctrl.loadProject(projPath)) {
        std::cerr << "[FAIL] Save/reload reference project failed\n";
        return 6;
    }
    if (ctrl.videoClips().size() != 8 || ctrl.graph().busCount() < 2) {
        std::cerr << "[FAIL] Reloaded reference project lost video slots or buses\n";
        return 7;
    }

    // -------------------------------------------------------------------------
    // 4. Real 1080p 4-Video & 8-Video Continuous Playback Benchmark (synthetic 1080p media, VM CPU)
    // -------------------------------------------------------------------------
    auto benchVideo = [&](video::LayoutTemplate tpl, uint32_t activeSlots, video::PreviewQuality q, const char* label) {
        ctrl.setVideoSettings(video::AspectRatioMode::Landscape_16_9, tpl, q);
        ctrl.resetVideoDecoders();
        const int kFrames = 10;
        const auto t0 = std::chrono::steady_clock::now();
        for (int f = 0; f < kFrames; ++f) {
            ctrl.clock().setPosition(static_cast<SamplePos>(f) * 1600); // 30 fps steps @ 48 kHz
            auto fr = ctrl.renderVideoPreviewFrame();
            if (!fr.valid()) {
                std::cerr << "[FAIL] Invalid frame during " << label << " benchmark\n";
                return false;
            }
        }
        const double elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const double avgMs = elapsedMs / kFrames;
        const double fps = 1000.0 / std::max(0.001, avgMs);
        const auto res = ctrl.resourceMonitor().sample();
        std::cout << "[BENCH-VIDEO][" << label << "] slots=" << activeSlots
                  << " avg=" << avgMs << " ms/frame (" << fps << " fps) RAM=" << res.residentMemoryMB << " MB\n";
        return true;
    };

    if (!benchVideo(video::LayoutTemplate::Grid_4, 4, video::PreviewQuality::Quarter, "4x1080p Quarter Preview") ||
        !benchVideo(video::LayoutTemplate::Grid_8, 8, video::PreviewQuality::Quarter, "8x1080p Quarter Preview")) {
        return 8;
    }

    // -------------------------------------------------------------------------
    // 5. Audio Buffer Benchmarks: 256 & 512 samples (simulated LoopbackSim clock)
    // -------------------------------------------------------------------------
    for (BufferSize buf : {BufferSize{256}, BufferSize{512}}) {
        if (!ctrl.openAudioEngine("loopback", "loopback-sim-0", 48000.0, buf, 8, 8)) {
            std::cerr << "[FAIL] openAudioEngine(" << buf << ") failed\n";
            return 9;
        }
        ctrl.play();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const uint64_t cbs = ctrl.telemetry().callbackCount.load();
        const uint64_t maxUs = ctrl.telemetry().maxCallbackUs.load();
        const uint64_t xruns = ctrl.telemetry().xrunCount.load();
        const double avgUs = cbs > 0 ? static_cast<double>(ctrl.telemetry().totalCallbackUs.load()) / static_cast<double>(cbs) : 0.0;
        ctrl.stop();
        ctrl.closeAudioEngine();
        std::cout << "[BENCH-AUDIO][Simulated LoopbackSim] buf=" << buf
                  << " callbacks=" << cbs << " avgUs=" << avgUs << " maxUs=" << maxUs << " xruns=" << xruns << "\n";
        if (cbs < 10) return 10;
    }

    // -------------------------------------------------------------------------
    // 6. Export Unified WAV & 8-Video 1080p MP4 Master with Tail Preservation
    // -------------------------------------------------------------------------
    const std::string wavOut = (workDir / "ref_master.wav").string();
    video::UnifiedExportSettings ws;
    ws.format = video::ExportFormat::WAV;
    ws.outputPath = wavOut;
    ws.rangeStartSample = 0;
    ws.rangeTotalSamples = 24000;
    ws.maxTailSamples = 12000;
    ws.audioBlockSize = 256;
    const auto wRes = ctrl.exportUnifiedMaster(ws);
    if (!wRes.success || !fs::exists(wavOut, ec)) {
        std::cerr << "[FAIL] Reference WAV export failed: " << wRes.errorMessage << "\n";
        return 11;
    }

    const std::string mp4Out = (workDir / "ref_8vid_master.mp4").string();
    video::UnifiedExportSettings ms = ws;
    ms.format = video::ExportFormat::MP4;
    ms.outputPath = mp4Out;
    ms.aspect = video::AspectRatioMode::Landscape_16_9;
    ms.layout = video::LayoutTemplate::Grid_8;
    ms.fps = 15;
    const auto mRes = ctrl.exportUnifiedMaster(ms);
    const auto mInfo = video::probeVideoFile(mp4Out);
    if (!mRes.success || !mInfo.valid || !mInfo.hasVideo || !mInfo.hasAudio ||
        mInfo.width != 1920 || mInfo.height != 1080) {
        std::cerr << "[FAIL] Reference 8-video 1080p MP4 export failed: " << mRes.errorMessage << "\n";
        return 12;
    }

    fs::remove_all(workDir, ec);
    std::cout << "[PASS] test_reference_8video_full_production_e2e (8x1080p, VST3/VSTi, 7 JMC FX, Save/Load, WAV+MP4, 256/512 benchmarks)\n";
    return 0;
}
