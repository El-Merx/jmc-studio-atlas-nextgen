#include "AtlasSessionController.hpp"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <thread>

namespace fs = std::filesystem;

int main() {
    using namespace atlas;

    const fs::path workDir = fs::temp_directory_path() / "atlas_multichannel_rec_test";
    std::error_code ec;
    fs::remove_all(workDir, ec);
    fs::create_directories(workDir, ec);

    ui::AtlasSessionController ctrl;
    ctrl.setRecordingDirectory(workDir.string());

    // 1. Open multichannel audio engine (8 physical inputs, 4 physical outputs — NO 2x2 limit!)
    if (!ctrl.openAudioEngine("sim", "", 48000.0, 256, 8, 4)) {
        std::cerr << "FAIL: Could not open 8x4 simulated multichannel engine.\n";
        return 1;
    }
    if (ctrl.activeInputChannels() != 8 || ctrl.activeOutputChannels() != 4) {
        std::cerr << "FAIL: Expected 8 IN / 4 OUT, got "
                  << ctrl.activeInputChannels() << " / " << ctrl.activeOutputChannels() << "\n";
        return 2;
    }

    // 2. Configure independent physical inputs: Track 0 -> Mono IN 3 (offset 2), New Track -> Stereo IN 5-6 (offset 4)
    if (!ctrl.setTrackInput(0, 2, 1)) {
        std::cerr << "FAIL: setTrackInput(0, 2, 1) failed.\n";
        return 3;
    }
    const size_t stereoTrack = ctrl.addAudioTrack("Stereo Overhead", 4, 2);
    ctrl.graph().track(0).recordArmed = true;
    ctrl.graph().track(stereoTrack).recordArmed = true;

    // 3. Verify RT-safe concurrent UI mutations while audio thread is actively running
    const std::string refBundle = ATLAS_REF_VST3_BUNDLE_PATH;
    for (int iter = 0; iter < 5; ++iter) {
        std::string err;
        if (!ctrl.insertVst3Effect(stereoTrack, refBundle, "41544C534741494E44454C4159303031", &err)) {
            std::cerr << "FAIL: Concurrent insertVst3Effect failed: " << err << "\n";
            return 4;
        }
        const size_t lastIdx = ctrl.graph().track(stereoTrack).inserts.size() - 1;
        ctrl.moveTrackInsert(stereoTrack, lastIdx, 0);
        ctrl.removeTrackInsert(stereoTrack, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    // 4. Record mono + stereo simultaneously for ~350 ms, then stop and verify auto-import into timeline
    if (!ctrl.startRecording(0)) {
        std::cerr << "FAIL: startRecording failed.\n";
        return 5;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    const auto takes = ctrl.stopRecording();

    if (takes.size() != 2) {
        std::cerr << "FAIL: Expected 2 recorded takes (mono + stereo), got " << takes.size() << "\n";
        return 6;
    }
    if (takes[0].channelCount != 1 || takes[1].channelCount != 2) {
        std::cerr << "FAIL: Channel counts mismatch: take0=" << takes[0].channelCount
                  << " take1=" << takes[1].channelCount << "\n";
        return 7;
    }
    if (ctrl.graph().track(0).clips.empty() || ctrl.graph().track(stereoTrack).clips.empty()) {
        std::cerr << "FAIL: Recorded takes were not automatically inserted into track timelines!\n";
        return 8;
    }
    if (ctrl.graph().track(stereoTrack).clips.back().channels != 2) {
        std::cerr << "FAIL: Imported stereo clip does not have 2 channels.\n";
        return 9;
    }

    // 5. Verify project save & reload preserves recorded audio clips and physical input routing
    const std::string projPath = (workDir / "session.atlasproj").string();
    if (!ctrl.saveProject(projPath)) {
        std::cerr << "FAIL: saveProject failed.\n";
        return 10;
    }

    ctrl.closeAudioEngine();

    ui::AtlasSessionController ctrl2;
    if (!ctrl2.loadProject(projPath)) {
        std::cerr << "FAIL: loadProject failed.\n";
        return 11;
    }
    if (ctrl2.graph().track(0).inputChannelOffset != 2 ||
        ctrl2.graph().track(stereoTrack).inputChannelOffset != 4 ||
        ctrl2.graph().track(stereoTrack).recordChannels != 2) {
        std::cerr << "FAIL: Physical input routing was not persisted across save/load.\n";
        return 12;
    }
    if (ctrl2.graph().track(0).clips.empty() || ctrl2.graph().track(stereoTrack).clips.empty()) {
        std::cerr << "FAIL: Recorded audio clips were not restored across save/load.\n";
        return 13;
    }

    fs::remove_all(workDir, ec);
    std::cout << "PASS: 8x4 multichannel open, mono+stereo recording, auto-import into timeline, "
              << "RT-safe concurrent VST3 mutations, and .atlasproj persistence verified.\n";
    return 0;
}
