// HIGH-03: during count-in, live input monitoring stays audible; at the end of the count-in no input
// samples are lost (recorded take is a gap-free ramp) and recording starts at the count-in boundary.
#include "AtlasSessionController.hpp"
#include "atlas/core/wav_reader.hpp"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <thread>

int main() {
    using namespace atlas;
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "atlas_countin_test";
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);

    ui::AtlasSessionController ctrl;
    ctrl.setRecordingDirectory(dir.string());
    if (!ctrl.openAudioEngine("sim", "", 48000.0, 256, 2, 2)) { std::cerr << "FAIL open\n"; return 1; }
    auto* sim = dynamic_cast<audio::LoopbackSimBackend*>(ctrl.audioBackend());
    if (!sim) { std::cerr << "FAIL backend type\n"; return 1; }
    sim->enableRampInput(true);

    ctrl.setBpm(240.0);                       // 1 bar = 4 beats * 0.25 s = 1 s = 48000 samples
    ctrl.graph().track(0).recordArmed = true;
    ctrl.graph().track(0).inputMonitoring = true;
    ctrl.graph().track(0).recordChannels = 1;
    const uint64_t counterAtStart = sim->rampFrameCounter();
    if (!ctrl.startRecording(1)) { std::cerr << "FAIL start: " << ctrl.lastError() << "\n"; return 1; }

    // Mid count-in: monitoring must be audible on the master peak telemetry.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const float peakDuring = ctrl.telemetry().masterPeakL.load();
    if (peakDuring <= 0.0f) { std::cerr << "FAIL: live monitoring muted during count-in\n"; return 1; }

    std::this_thread::sleep_for(std::chrono::milliseconds(1300));   // past count-in, ~0.3 s of recording
    const auto takes = ctrl.stopRecording();
    if (takes.size() != 1) { std::cerr << "FAIL takes\n"; return 1; }

    core::WavFileData d;
    if (!core::readWavFloat(takes[0].wavPath, d) || d.samples.empty()) { std::cerr << "FAIL read\n"; return 1; }
    const auto& s = d.samples[0];
    if (s.size() < 4000) { std::cerr << "FAIL: too short " << s.size() << "\n"; return 1; }
    for (size_t i = 1; i < s.size(); ++i) {
        if (s[i] - s[i - 1] != 1.0f) { std::cerr << "FAIL: gap/discontinuity at " << i << " (" << s[i - 1] << "->" << s[i] << ")\n"; return 1; }
    }
    const double first = s[0];
    const double expected = static_cast<double>(counterAtStart) + 48000.0;
    if (std::fabs(first - expected) > 2.0 * 256.0 + 512.0) { std::cerr << "FAIL: record start " << first << " vs expected ~" << expected << "\n"; return 1; }
    std::cout << "PASS first=" << first << " expected~" << expected << " frames=" << s.size() << "\n";
    return 0;
}
