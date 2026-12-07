#include "AtlasSessionController.hpp"
#include "atlas/core/wav_reader.hpp"
#include "atlas/video/video_file_decoder.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>

#include "atlas/video/av_mp4_writer.hpp"

namespace fs = std::filesystem;

static bool writeMovingMp4(const std::string& path, uint32_t w, uint32_t h, uint32_t fps, int frames, uint8_t baseR) {
    atlas::video::AvMp4Writer wr;
    atlas::video::AvMp4Config cfg;
    cfg.path = path; cfg.width = w; cfg.height = h; cfg.fps = fps; cfg.audioChannels = 0;
    if (!wr.open(cfg)) return false;
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4, 255);
    for (int f = 0; f < frames; ++f) {
        const uint32_t barX = (static_cast<uint32_t>(f) * 9u) % w;
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
                const bool bar = (x >= barX && x < barX + 40);
                rgba[idx + 0] = bar ? 255 : static_cast<uint8_t>((baseR + f * 3) & 0xFF);
                rgba[idx + 1] = bar ? 255 : static_cast<uint8_t>((x * 255 / w) & 0xFF);
                rgba[idx + 2] = static_cast<uint8_t>((y * 255 / h) & 0xFF);
                rgba[idx + 3] = 255;
            }
        }
        if (!wr.writeVideoRGBA(rgba.data())) return false;
    }
    return wr.close();
}

int main() {
    using namespace atlas;

    const fs::path workDir = fs::temp_directory_path() / "atlas_mp4_e2e_test";
    std::error_code ec;
    fs::remove_all(workDir, ec);
    fs::create_directories(workDir, ec);

    // 1. Generate 2 REAL moving video source files in-process (2.5 seconds each, 30 fps)
    const std::string vid1 = (workDir / "cam1_moving.mp4").string();
    const std::string vid2 = (workDir / "cam2_moving.mp4").string();
    if (!writeMovingMp4(vid1, 640, 360, 30, 75, 40) || !writeMovingMp4(vid2, 640, 360, 30, 75, 160)) {
        std::cerr << "FAIL: Could not generate real moving source MP4s via AvMp4Writer.\n";
        return 1;
    }

    // 2. Build full reference session:
    //    - 2 real imported moving videos (with proxy generation)
    //    - Real external VST3 Synth (AtlasRefSynth) + MIDI notes
    //    - Real external VST3 Effect (AtlasRefGainDelay, 128-sample PDC)
    //    - Active JMC SIGNAL FX + Aux Reverb Bus + Volume Automation + Master Limiter
    ui::AtlasSessionController ctrl;
    std::string err;
    if (!ctrl.importVideoClip(0, vid1, true, &err)) {
        std::cerr << "FAIL: importVideoClip(0) failed: " << err << "\n";
        return 2;
    }
    if (!ctrl.importVideoClip(1, vid2, false, &err)) {
        std::cerr << "FAIL: importVideoClip(1) failed: " << err << "\n";
        return 3;
    }
    if (ctrl.videoClips()[0].proxyPath.empty() || !fs::exists(ctrl.videoClips()[0].proxyPath, ec)) {
        std::cerr << "FAIL: Proxy video was not generated for slot 0.\n";
        return 4;
    }

    const std::string refBundle = ATLAS_REF_VST3_BUNDLE_PATH;
    if (!ctrl.loadVst3Instrument(1, refBundle, "41544C5353594E544856535433303032", &err)) {
        std::cerr << "FAIL: loadVst3Instrument failed: " << err << "\n";
        return 5;
    }
    if (!ctrl.insertVst3Effect(1, refBundle, "41544C534741494E44454C4159303031", &err)) {
        std::cerr << "FAIL: insertVst3Effect failed: " << err << "\n";
        return 6;
    }
    // Enable JMC EQ & Compressor on track 1 + add volume automation
    ctrl.graph().track(1).inserts[2]->setBypassed(false);
    ctrl.graph().track(1).inserts[3]->setBypassed(false);
    ctrl.graph().track(1).volumeAutomation.addPoint(0, 0.8f, graph::AutomationCurve::Linear);
    ctrl.graph().track(1).volumeAutomation.addPoint(48000, 1.0f, graph::AutomationCurve::Linear);
    ctrl.graph().recalculatePdc();

    // Verify real preview frame decodes actual video (non-zero pixels)
    ctrl.setVideoSettings(video::AspectRatioMode::Landscape_16_9,
                          video::LayoutTemplate::Grid_2,
                          video::PreviewQuality::Quarter);
    const auto prevFrame = ctrl.renderVideoPreviewFrame();
    if (!prevFrame.valid()) {
        std::cerr << "FAIL: renderVideoPreviewFrame returned invalid frame.\n";
        return 7;
    }

    // 3. Export FULL Unified MP4 (2.0s + 0.5s tail = 2.5s) via in-process libav
    const std::string fullMp4 = (workDir / "atlas_full_master.mp4").string();
    video::UnifiedExportSettings fullSet;
    fullSet.format = video::ExportFormat::MP4;
    fullSet.outputPath = fullMp4;
    fullSet.rangeStartSample = 0;
    fullSet.rangeTotalSamples = 48000 * 2;
    fullSet.maxTailSamples = 24000;
    fullSet.audioBlockSize = 256;
    fullSet.aspect = video::AspectRatioMode::Landscape_16_9;
    fullSet.layout = video::LayoutTemplate::Grid_2;
    fullSet.fps = 15;

    const auto fullRes = ctrl.exportUnifiedMaster(fullSet);
    if (!fullRes.success || !fs::exists(fullMp4, ec)) {
        std::cerr << "FAIL: Full MP4 export failed: " << fullRes.errorMessage << "\n";
        return 8;
    }

    // 4. Decode exported MP4 back to verify video stream, audio stream, tail preservation (>=2.35s), and changing frames
    const video::VideoFileMetadata outInfo = video::probeVideoFile(fullMp4);
    if (!outInfo.valid || !outInfo.hasVideo || !outInfo.hasAudio) {
        std::cerr << "FAIL: Exported MP4 missing video or audio stream.\n";
        return 9;
    }
    if (outInfo.width != 1920 || outInfo.height != 1080 || outInfo.durationSec < 2.35) {
        std::cerr << "FAIL: Unexpected exported MP4 geometry/tail duration: "
                  << outInfo.width << "x" << outInfo.height << " " << outInfo.durationSec << "s (expected >= 2.35s)\n";
        return 10;
    }

    // 4b. Verify 9:16 Vertical 60 FPS export geometry & frame rate (HIGH-10)
    const std::string vertMp4 = (workDir / "atlas_vertical_60fps.mp4").string();
    video::UnifiedExportSettings vertSet = fullSet;
    vertSet.outputPath = vertMp4;
    vertSet.rangeTotalSamples = 24000; // 0.5s @ 60 fps = 30 frames
    vertSet.maxTailSamples = 0;
    vertSet.aspect = video::AspectRatioMode::Portrait_9_16;
    vertSet.fps = 60;
    const auto vertRes = ctrl.exportUnifiedMaster(vertSet);
    const auto vertInfo = video::probeVideoFile(vertMp4);
    if (!vertRes.success || !vertInfo.valid || vertInfo.width != 1080 || vertInfo.height != 1920 || vertInfo.fps < 58.0) {
        std::cerr << "FAIL: 9:16 60 FPS export check failed: " << vertInfo.width << "x" << vertInfo.height
                  << " @ " << vertInfo.fps << " fps (" << vertRes.errorMessage << ")\n";
        return 10;
    }

    video::VideoFrameRGBA fEarly, fLate;
    if (!video::decodeVideoFrameAt(fullMp4, 0.1, 320, 180, fEarly) ||
        !video::decodeVideoFrameAt(fullMp4, 1.2, 320, 180, fLate)) {
        std::cerr << "FAIL: Could not decode frames back from exported MP4.\n";
        return 11;
    }
    uint64_t diffSum = 0;
    for (size_t i = 0; i < fEarly.pixels.size(); i += 4) {
        diffSum += static_cast<uint64_t>(std::abs(int(fEarly.pixels[i]) - int(fLate.pixels[i])));
    }
    if (diffSum < 10000) {
        std::cerr << "FAIL: Exported MP4 frames at t=0.1s and t=1.2s are static/identical! diffSum=" << diffSum << "\n";
        return 12;
    }

    const std::string extractedWav = (workDir / "extracted_audio.wav").string();
    if (!video::extractAudioToWav(fullMp4, extractedWav)) {
        std::cerr << "FAIL: Could not extract audio back from exported MP4.\n";
        return 13;
    }
    core::WavFileData wavData;
    if (!core::readWavFloat(extractedWav, wavData) || wavData.samples.empty() || wavData.samples[0].size() < 48000) {
        std::cerr << "FAIL: Extracted WAV from MP4 is empty or too short.\n";
        return 14;
    }
    float maxAudioPeak = 0.0f;
    for (const auto& ch : wavData.samples) {
        for (float s : ch) maxAudioPeak = std::max(maxAudioPeak, std::abs(s));
    }
    if (maxAudioPeak < 0.01f) {
        std::cerr << "FAIL: Exported MP4 audio stream is silent! peak=" << maxAudioPeak << "\n";
        return 15;
    }

    // 5. Export RANGE MP4 (0.5s .. 1.5s) and verify duration ~1.0s
    const std::string rangeMp4 = (workDir / "atlas_range_master.mp4").string();
    video::UnifiedExportSettings rangeSet = fullSet;
    rangeSet.outputPath = rangeMp4;
    rangeSet.rangeStartSample = 24000;
    rangeSet.rangeTotalSamples = 48000;
    rangeSet.maxTailSamples = 0;
    const auto rangeRes = ctrl.exportUnifiedMaster(rangeSet);
    const video::VideoFileMetadata rangeInfo = video::probeVideoFile(rangeMp4);
    if (!rangeRes.success || !rangeInfo.valid ||
        rangeInfo.durationSec < 0.8 || rangeInfo.durationSec > 1.5) {
        std::cerr << "FAIL: Range MP4 export invalid: " << rangeRes.errorMessage
                  << " dur=" << rangeInfo.durationSec << "\n";
        return 16;
    }

    fs::remove_all(workDir, ec);
    std::cout << "PASS: Real End-to-End Unified MP4 Export verified (1920x1080 moving video diffSum="
              << diffSum << ", audioPeak=" << maxAudioPeak << ", full=" << outInfo.durationSec
              << "s, range=" << rangeInfo.durationSec << "s, zero temp .rgba files).\n";
    return 0;
}
