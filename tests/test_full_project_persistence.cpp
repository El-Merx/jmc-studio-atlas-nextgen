// CRIT-03: save -> reload into a fresh controller must reproduce the SAME audio bit-exactly and the
// same video/canvas state (built-in instruments, buses, sends, master, overdub offset, VST3, video clips).
#include "AtlasSessionController.hpp"
#include "atlas/core/wav_reader.hpp"
#include "atlas/core/wav_writer.hpp"

#include <cmath>
#include <filesystem>
#include <iostream>

namespace fs = std::filesystem;
using namespace atlas;

static bool fail(const char* m) { std::cerr << "FAIL: " << m << "\n"; return false; }

int main() {
    const fs::path dir = fs::temp_directory_path() / "atlas_persist_test";
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);

    // Overdub-style WAV (1 s tone) imported with a 512-sample latency trim.
    const std::string wav = (dir / "take.wav").string();
    {
        core::WavWriter w; w.open(wav, 48000, 1);
        std::vector<float> s(48000);
        for (size_t i = 0; i < s.size(); ++i) s[i] = 0.4f * std::sin(2.0 * 3.14159265358979 * 440.0 * double(i) / 48000.0);
        w.writeInterleavedFloat(s.data(), s.size());
        w.close();
    }

    ui::AtlasSessionController a;
    const size_t tr = a.addAudioTrack("Overdub", 0, 1);
    graph::AudioClip clip;
    if (!core::loadRecordedTakeAsClip(wav, 1000, 512, clip)) return fail("load take"), 1;
    a.graph().track(tr).clips.push_back(clip);
    a.graph().track(tr).gainLinear = 0.8f;
    a.graph().track(tr).pan = -0.3f;
    a.graph().track(tr).volumeAutomation.addPoint(0, 0.5f);
    a.graph().track(tr).volumeAutomation.addPoint(48000, 1.0f);
    std::string err;
    if (!a.insertVst3Effect(tr, ATLAS_REF_VST3_BUNDLE_PATH, "41544C534741494E44454C4159303031", &err)) return fail(err.c_str()), 1;
    a.graph().track(tr).sends.push_back(graph::SendRoute{0, 0.3f, true});

    video::VideoClipTrack vc;
    vc.name = "cam1.mp4"; vc.sourcePath = (dir / "missing_cam1.mp4").string(); vc.slotIndex = 3;
    vc.timelineStartSec = 1.25; vc.durationSec = 7.5; vc.sourceFps = 29.97;
    vc.transform.posX = 0.1f; vc.transform.scale = 1.3f; vc.transform.cropLeft = 0.05f;
    vc.color.temperature = 0.4f; vc.color.brightness = -0.1f;
    vc.calibration.offsetMs = 42.0; vc.calibration.driftPpm = 12.5;
    a.videoClips().push_back(vc);
    a.setVideoSettings(video::AspectRatioMode::Portrait_9_16, video::LayoutTemplate::Grid_4, video::PreviewQuality::Half);

    const auto before = a.graph().renderOfflineToBuffer(0, 96000, 256, 0);
    const std::string proj = (dir / "s.atlasproj").string();
    if (!a.saveProject(proj)) return fail("save"), 1;

    ui::AtlasSessionController b;
    if (!b.loadProject(proj)) return fail("load"), 1;
    const auto after = b.graph().renderOfflineToBuffer(0, 96000, 256, 0);

    if (b.graph().trackCount() != a.graph().trackCount()) return fail("track count"), 1;
    if (b.graph().busCount() != a.graph().busCount()) return fail("bus count"), 1;
    const auto& ct = b.graph().track(tr);
    if (ct.clips.size() != 1 || ct.clips[0].sourceOffsetFrames != 512 || ct.clips[0].timelineStart != 1000) return fail("overdub offset/start"), 1;
    if (ct.sends.size() != 1 || !ct.sends[0].preFader) return fail("sends"), 1;
    if (ct.inserts.size() != a.graph().track(tr).inserts.size()) return fail("inserts (VST3)"), 1;
    if (b.videoClips().size() != a.videoClips().size()) return fail("video clip count"), 1;
    const video::VideoClipTrack* rv = nullptr;
    for (const auto& v : b.videoClips()) if (v.name == "cam1.mp4") rv = &v;
    if (!rv || rv->slotIndex != 3 || rv->calibration.driftPpm != 12.5 || rv->calibration.offsetMs != 42.0 ||
        rv->transform.scale != 1.3f || rv->transform.cropLeft != 0.05f || rv->color.temperature != 0.4f ||
        rv->timelineStartSec != 1.25) return fail("video clip state"), 1;
    if (b.lastLoadReport().missingMedia.empty()) return fail("missing media must be reported, not dropped"), 1;
    if (a.graph().masterInserts().size() != b.graph().masterInserts().size()) return fail("master inserts"), 1;

    float maxDiff = 0.0f;
    for (int c = 0; c < 2; ++c)
        for (SamplePos i = 0; i < 96000; ++i)
            maxDiff = std::max(maxDiff, std::fabs(before.channelData(c)[i] - after.channelData(c)[i]));
    if (maxDiff > 1e-6f) { std::cerr << "FAIL: PCM parity maxDiff=" << maxDiff << "\n"; return 1; }
    float peak = 0; for (SamplePos i = 0; i < 96000; ++i) peak = std::max(peak, std::fabs(after.channelData(0)[i]));
    if (peak < 0.01f) return fail("silent render (test would be vacuous)"), 1;
    std::cout << "PASS maxDiff=" << maxDiff << " peak=" << peak << "\n";
    return 0;
}
