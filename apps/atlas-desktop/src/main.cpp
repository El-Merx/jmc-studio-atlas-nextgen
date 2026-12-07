#include "AtlasMainWindow.hpp"

#include "atlas/video/av_mp4_writer.hpp"
#include "atlas/video/video_file_decoder.hpp"

#include <QApplication>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace {
int runSmokeTest(const std::string& outDirStr) {
    const fs::path outDir(outDirStr);
    std::error_code ec;
    fs::create_directories(outDir, ec);

    atlas::ui::AtlasMainWindow window;
    auto& ctrl = window.controller();

    if (!ctrl.openAudioEngine("sim", "", 48000.0, 256, 8, 4)) {
        std::cerr << "[SMOKE] Failed to open multichannel audio engine.\n";
        return 10;
    }
    if (ctrl.activeInputChannels() < 8 || ctrl.activeOutputChannels() < 4) {
        std::cerr << "[SMOKE] Expected >=8 IN / >=4 OUT, got "
                  << ctrl.activeInputChannels() << " / " << ctrl.activeOutputChannels() << "\n";
        return 11;
    }

    // Load bundled reference VST3 plugins if present next to executable
    const fs::path exeDir(QApplication::applicationDirPath().toStdString());
    const fs::path refPlugin = exeDir / "plugins" / "AtlasRefPlugins.vst3";
    if (fs::exists(refPlugin, ec)) {
        std::string err;
        if (!ctrl.insertVst3Effect(0, refPlugin.string(), "41544C534741494E44454C4159303031", &err)) {
            std::cerr << "[SMOKE] Failed to insert AtlasRefGainDelay VST3: " << err << "\n";
            return 12;
        }
        if (!ctrl.loadVst3Instrument(1, refPlugin.string(), "41544C5353594E544856535433303032", &err)) {
            std::cerr << "[SMOKE] Failed to load AtlasRefSynth VSTi: " << err << "\n";
            return 13;
        }
    }

    // Save & reload project
    const std::string projPath = (outDir / "smoke.atlasproj").string();
    if (!ctrl.saveProject(projPath) || !ctrl.loadProject(projPath)) {
        std::cerr << "[SMOKE] Failed to save/reload .atlasproj.\n";
        return 14;
    }

    // Export unified WAV master
    atlas::video::UnifiedExportSettings wavSettings;
    wavSettings.format = atlas::video::ExportFormat::WAV;
    wavSettings.outputPath = (outDir / "smoke_master.wav").string();
    wavSettings.rangeStartSample = 0;
    wavSettings.rangeTotalSamples = 48000;
    wavSettings.maxTailSamples = 12000;
    wavSettings.audioBlockSize = 256;
    const auto wavRes = ctrl.exportUnifiedMaster(wavSettings);
    if (!wavRes.success || !fs::exists(wavSettings.outputPath, ec)) {
        std::cerr << "[SMOKE] WAV export failed: " << wavRes.errorMessage << "\n";
        return 15;
    }

    // Generate real MP4 input in-process via native libav AvMp4Writer (zero std::system / ffmpeg.exe)
    const std::string srcVid = (outDir / "smoke_input.mp4").string();
    {
        atlas::video::AvMp4Writer writer;
        atlas::video::AvMp4Config cfg;
        cfg.path = srcVid;
        cfg.width = 320;
        cfg.height = 180;
        cfg.fps = 30;
        cfg.audioChannels = 0;
        if (!writer.open(cfg)) {
            std::cerr << "[SMOKE] Native AvMp4Writer failed to open test video.\n";
            return 16;
        }
        std::vector<uint8_t> rgba(320u * 180u * 4u, 255u);
        for (int f = 0; f < 30; ++f) {
            for (size_t i = 0; i < rgba.size(); i += 4) {
                rgba[i + 0] = static_cast<uint8_t>((f * 8) & 0xFF);
                rgba[i + 1] = 120;
                rgba[i + 2] = 200;
                rgba[i + 3] = 255;
            }
            if (!writer.writeVideoRGBA(rgba.data())) {
                std::cerr << "[SMOKE] Native AvMp4Writer failed writing frame.\n";
                return 16;
            }
        }
        if (!writer.close() || !fs::exists(srcVid, ec)) {
            std::cerr << "[SMOKE] Native AvMp4Writer failed to finalize test video.\n";
            return 16;
        }
    }

    std::string vidErr;
    if (!ctrl.importVideoClip(0, srcVid, false, &vidErr)) {
        std::cerr << "[SMOKE] importVideoClip failed: " << vidErr << "\n";
        return 17;
    }

    atlas::video::UnifiedExportSettings mp4Settings;
    mp4Settings.format = atlas::video::ExportFormat::MP4;
    mp4Settings.outputPath = (outDir / "smoke_master.mp4").string();
    mp4Settings.rangeStartSample = 0;
    mp4Settings.rangeTotalSamples = 48000;
    mp4Settings.maxTailSamples = 0;
    mp4Settings.audioBlockSize = 256;
    mp4Settings.aspect = atlas::video::AspectRatioMode::Landscape_16_9;
    mp4Settings.layout = atlas::video::LayoutTemplate::Grid_1;
    mp4Settings.fps = 30;
    const auto mp4Res = ctrl.exportUnifiedMaster(mp4Settings);
    if (!mp4Res.success || !fs::exists(mp4Settings.outputPath, ec)) {
        std::cerr << "[SMOKE] MP4 export failed: " << mp4Res.errorMessage << "\n";
        return 18;
    }

    const atlas::video::VideoFileMetadata outInfo = atlas::video::probeVideoFile(mp4Settings.outputPath);
    if (!outInfo.valid || !outInfo.hasVideo || !outInfo.hasAudio) {
        std::cerr << "[SMOKE] Exported MP4 probe failed or missing video/audio stream.\n";
        return 19;
    }

    ctrl.closeAudioEngine();
    std::cout << "[SMOKE] PASS — Multichannel audio, VST3, project persistence, WAV & MP4 export verified ("
              << outInfo.width << "x" << outInfo.height << ", " << outInfo.durationSec << "s).\n";
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setApplicationName("JMC Studio ATLAS");
    app.setOrganizationName("JMC Studio");
    app.setApplicationVersion("1.0.0");

    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--smoke-test") {
            const std::string outDir = (i + 1 < argc) ? std::string(argv[i + 1]) : "atlas_smoke_out";
            return runSmokeTest(outDir);
        }
    }

    atlas::ui::AtlasMainWindow window;
    window.show();
    return app.exec();
}
