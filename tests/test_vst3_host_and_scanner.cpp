#include "atlas/graph/audio_graph.hpp"
#include "atlas/vst3/plugin_registry.hpp"
#include "atlas/vst3/vst3_host.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>

namespace fs = std::filesystem;

static std::string findScannerExecutable() {
#ifdef ATLAS_PLUGIN_SCANNER_PATH
    if (fs::exists(ATLAS_PLUGIN_SCANNER_PATH)) {
        return ATLAS_PLUGIN_SCANNER_PATH;
    }
#endif
#ifdef _WIN32
    const char* candidates[] = {
        "./atlas_plugin_scanner.exe",
        "./Release/atlas_plugin_scanner.exe",
        "./Debug/atlas_plugin_scanner.exe",
        "../atlas_plugin_scanner.exe"
    };
#else
    const char* candidates[] = {
        "./atlas_plugin_scanner",
        "../atlas_plugin_scanner"
    };
#endif
    for (const char* c : candidates) {
        if (fs::exists(c)) return fs::absolute(c).string();
    }
    return {};
}

int main() {
    using namespace atlas;

    const std::string refBundle = ATLAS_REF_VST3_BUNDLE_PATH;
    if (!fs::exists(refBundle)) {
        std::cerr << "FAIL: Reference VST3 bundle missing at: " << refBundle << "\n";
        return 1;
    }

    // 1. Out-of-process scan of REAL compiled VST3 bundle + corrupt bundle quarantine
    const std::string scannerExe = findScannerExecutable();
    if (scannerExe.empty()) {
        std::cerr << "FAIL: atlas_plugin_scanner executable not found.\n";
        return 2;
    }

    const fs::path scanDir = fs::temp_directory_path() / "atlas_vst3_real_scan_test";
    std::error_code ec;
    fs::remove_all(scanDir, ec);
    fs::create_directories(scanDir, ec);

    // Copy real reference .vst3 bundle + create corrupt .vst3 file in the same scan dir
    fs::copy(refBundle, scanDir / "AtlasRefPlugins.vst3", fs::copy_options::recursive, ec);
    const fs::path badVst = scanDir / "CorruptDummy.vst3";
    {
        std::ofstream f(badVst, std::ios::binary);
        f << "NOT_A_REAL_VST3_BINARY";
    }

    vst3::PluginRegistry reg;
    const size_t validBundles = reg.scanDirectories({scanDir.string()}, scannerExe);
    const auto validClasses = reg.search("", false, false);
    if (validBundles < 1 || validClasses.size() < 2) {
        std::cerr << "FAIL: Expected >=1 valid bundle and >=2 classes from AtlasRefPlugins.vst3, got bundles="
                  << validBundles << " classes=" << validClasses.size() << "\n";
        return 3;
    }
    size_t quarantinedCount = 0;
    for (const auto& p : reg.search("", false, true)) {
        if (p.quarantined) ++quarantinedCount;
    }
    if (quarantinedCount < 1) {
        std::cerr << "FAIL: Corrupt bundle was not quarantined.\n";
        return 4;
    }

    // 2. Load REAL AtlasRefGainDelay VST3 Effect: verify 128-sample PDC, DSP, param automation, IBStream state
    auto fx1 = std::make_shared<vst3::Vst3PluginInstance>();
    if (!fx1->load(refBundle, "41544C534741494E44454C4159303031")) {
        std::cerr << "FAIL: Could not load AtlasRefGainDelay: " << fx1->lastError() << "\n";
        return 5;
    }
    fx1->prepare(48000.0, 256, 2);
    if (fx1->getLatencySamples() != 128) {
        std::cerr << "FAIL: Expected 128-sample PDC on AtlasRefGainDelay, got " << fx1->getLatencySamples() << "\n";
        return 6;
    }

    // Default gain param (ID 100) is 0.5 -> gain 1.0x. Set to 0.25 -> gain 0.5x.
    fx1->setParameterNormalized(100, 0.25);
    dsp::AudioBuffer buf(2, 256);
    buf.clear(256);
    buf.channelData(0)[0] = 0.8f;
    buf.channelData(1)[0] = 0.8f;
    fx1->process(buf, 256);

    // Impulse must appear at sample 128 with amplitude ~0.2 (0.8 * 0.25)
    if (std::abs(buf.channelData(0)[0]) > 1e-5f ||
        std::abs(buf.channelData(0)[128] - 0.2f) > 1e-3f) {
        std::cerr << "FAIL: AtlasRefGainDelay impulse mismatch: [0]=" << buf.channelData(0)[0]
                  << " [128]=" << buf.channelData(0)[128] << "\n";
        return 7;
    }

    // Save IBStream state and restore into a brand-new instance
    const auto savedFxState = fx1->saveState();
    if (savedFxState.size() < 8) {
        std::cerr << "FAIL: AtlasRefGainDelay saveState() returned empty/short state.\n";
        return 8;
    }
    auto fx2 = std::make_shared<vst3::Vst3PluginInstance>();
    if (!fx2->load(refBundle, "41544C534741494E44454C4159303031") || !fx2->loadState(savedFxState)) {
        std::cerr << "FAIL: AtlasRefGainDelay loadState() failed.\n";
        return 9;
    }
    if (std::abs(fx2->getParameterNormalized(100) - 0.25) > 1e-4) {
        std::cerr << "FAIL: Restored VST3 param mismatch: " << fx2->getParameterNormalized(100) << "\n";
        return 10;
    }

    // 3. Load REAL AtlasRefSynth VSTi: verify MIDI note synthesis + AudioGraph RT vs Offline parity
    auto synth = std::make_shared<vst3::Vst3PluginInstance>();
    if (!synth->load(refBundle, "41544C5353594E544856535433303032")) {
        std::cerr << "FAIL: Could not load AtlasRefSynth: " << synth->lastError() << "\n";
        return 11;
    }
    if (!synth->isInstrument() || !synth->acceptsMidi()) {
        std::cerr << "FAIL: AtlasRefSynth should report isInstrument=true and acceptsMidi=true.\n";
        return 12;
    }
    synth->prepare(48000.0, 256, 2);

    graph::AudioGraph g;
    g.setBpm(120.0);
    const size_t tIdx = g.addTrack("VST3 Synth Track");
    g.track(tIdx).instrument = synth;
    g.track(tIdx).inserts.push_back(fx2);
    midi::MidiClip mc;
    mc.name = "Ref Note";
    mc.addNote(0, 960, 69, 100, 0); // A4 = 440 Hz
    g.track(tIdx).midiClips.push_back(std::move(mc));
    g.prepare(48000.0, 256);

    if (g.totalGraphLatencySamples() != 128) {
        std::cerr << "FAIL: AudioGraph PDC did not pick up VST3 128-sample latency.\n";
        return 13;
    }

    // Real-time block-by-block render
    g.reset();
    dsp::AudioBuffer rtOut(2, 2048);
    dsp::AudioBuffer blk(2, 256);
    float maxRtPeak = 0.0f;
    for (SamplePos pos = 0; pos < 2048; pos += 256) {
        g.processBlock(pos, nullptr, blk, 256, nullptr, nullptr);
        for (BufferSize i = 0; i < 256; ++i) {
            rtOut.channelData(0)[pos + i] = blk.channelData(0)[i];
            rtOut.channelData(1)[pos + i] = blk.channelData(1)[i];
            maxRtPeak = std::max(maxRtPeak, std::abs(blk.channelData(0)[i]));
        }
    }
    if (maxRtPeak < 0.01f) {
        std::cerr << "FAIL: AtlasRefSynth produced silence! peak=" << maxRtPeak << "\n";
        return 14;
    }

    // Offline render parity check
    const auto offOut = g.renderOfflineToBuffer(0, 2048, 256, 0);
    float maxDiff = 0.0f;
    for (BufferSize i = 0; i < 2048; ++i) {
        maxDiff = std::max(maxDiff, std::abs(rtOut.channelData(0)[i] - offOut.channelData(0)[i]));
    }
    if (maxDiff > 1e-4f) {
        std::cerr << "FAIL: Real VST3 RT vs Offline parity mismatch: maxDiff=" << maxDiff << "\n";
        return 15;
    }

    fs::remove_all(scanDir, ec);
    std::cout << "PASS: Real VST3 Effect (128-sample PDC, param automation, IBStream state) + "
              << "Real VST3 Synth (MIDI, RT vs Offline parity maxDiff=" << maxDiff
              << ") + Out-of-process scanner & quarantine verified.\n";
    return 0;
}
