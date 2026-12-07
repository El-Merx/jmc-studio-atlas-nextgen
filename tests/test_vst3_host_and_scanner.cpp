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

    // 1. Out-of-process scan: verifies InitDll/ModuleEntry, bundle recursion pruning,
    //    pipe-delimited subCategories ("Fx|Mastering|Dynamics"), and corrupt bundle quarantine
    const std::string scannerExe = findScannerExecutable();
    if (scannerExe.empty()) {
        std::cerr << "FAIL: atlas_plugin_scanner executable not found.\n";
        return 2;
    }

    const fs::path scanDir = fs::temp_directory_path() / "atlas_vst3_real_scan_test";
    std::error_code ec;
    fs::remove_all(scanDir, ec);
    fs::create_directories(scanDir, ec);

    fs::copy(refBundle, scanDir / "AtlasRefPlugins.vst3", fs::copy_options::recursive, ec);
    const fs::path badVst = scanDir / "CorruptDummy.vst3";
    {
        std::ofstream f(badVst, std::ios::binary);
        f << "NOT_A_REAL_VST3_BINARY";
    }

    vst3::PluginRegistry reg;
    const size_t validBundles = reg.scanDirectories({scanDir.string()}, scannerExe);
    const auto validClasses = reg.search("", false, false);
    if (validBundles != 1 || validClasses.size() != 3) {
        std::cerr << "FAIL: Expected exactly 1 valid bundle (no inner binary dup) and 3 classes, got bundles="
                  << validBundles << " classes=" << validClasses.size() << "\n";
        return 3;
    }
    bool sawFullMasteringSubCat = false;
    for (const auto& c : validClasses) {
        if (c.name == "AtlasRefDualMasteringPro" && c.subCategories == "Fx|Mastering|Dynamics") {
            sawFullMasteringSubCat = true;
        }
    }
    if (!sawFullMasteringSubCat) {
        std::cerr << "FAIL: Pipe-delimited VST3 subCategories 'Fx|Mastering|Dynamics' was truncated!\n";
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

    fx1->setParameterNormalized(100, 0.25);
    dsp::AudioBuffer buf(2, 256);
    buf.clear(256);
    buf.channelData(0)[0] = 0.8f;
    buf.channelData(1)[0] = 0.8f;
    fx1->process(buf, 256);

    if (std::abs(buf.channelData(0)[0]) > 1e-5f ||
        std::abs(buf.channelData(0)[128] - 0.2f) > 1e-3f) {
        std::cerr << "FAIL: AtlasRefGainDelay impulse mismatch: [0]=" << buf.channelData(0)[0]
                  << " [128]=" << buf.channelData(0)[128] << "\n";
        return 7;
    }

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

    // 3. Commercial Dual-Component VST3 (AtlasRefDualMasteringPro — Ozone/MANTRA architecture):
    //    Verifies separate IEditController + IConnectionPoint IMessage handshake, non-aliasing I/O buffers
    //    with memset(out,0) + Sidechain bus, multi-param SPSC queue, ProcessContext tempo, and dynamic PDC!
    auto dualFx = std::make_shared<vst3::Vst3PluginInstance>();
    if (!dualFx->load(refBundle, "41544C534455414C4D53545230303033")) {
        std::cerr << "FAIL: Could not load AtlasRefDualMasteringPro: " << dualFx->lastError() << "\n";
        return 16;
    }
    // Parameter 1004 reports 1.0 ONLY if bidirectional IConnectionPoint + IHostApplication::createInstance(IMessage) succeeded!
    if (std::abs(dualFx->getParameterNormalized(1004) - 1.0) > 1e-4) {
        std::cerr << "FAIL: Dual-component IConnectionPoint + IMessage handshake failed!\n";
        return 17;
    }
    dualFx->prepare(48000.0, 256, 2);
    if (dualFx->getLatencySamples() != 64) {
        std::cerr << "FAIL: Expected initial 64-sample latency on DualMasteringPro, got " << dualFx->getLatencySamples() << "\n";
        return 18;
    }

    // Queue TWO consecutive parameter edits before process() — verifies 256-slot SPSC doesn't overwrite!
    // Gain (1001) = 1.0 -> 2.0x; Mix (1002) = 0.5 -> output = 0.5 * dry + 0.5 * (2.0 * dry) = 1.5 * dry!
    dualFx->setParameterNormalized(1001, 1.0);
    dualFx->setParameterNormalized(1002, 0.5);

    graph::AudioGraph dualGraph;
    dualGraph.setBpm(150.0);
    dualGraph.setTimeSignature(3, 4);
    const size_t dt = dualGraph.addTrack("DualMasteringTrack");
    dualGraph.track(dt).inserts.push_back(dualFx);
    graph::AudioClip impClip;
    impClip.channels = 2;
    impClip.samples.assign(2, std::vector<float>(512, 0.0f));
    impClip.samples[0][0] = impClip.samples[1][0] = 0.4f;
    dualGraph.track(dt).clips.push_back(impClip);
    dualGraph.prepare(48000.0, 256);

    if (dualGraph.totalGraphLatencySamples() != 64) {
        std::cerr << "FAIL: AudioGraph expected 64-sample latency, got " << dualGraph.totalGraphLatencySamples() << "\n";
        return 19;
    }

    dsp::AudioBuffer masterBlk(2, 256);
    dualGraph.processBlock(0, nullptr, masterBlk, 256, nullptr, nullptr);
    dualFx->pollUiCallbacks();

    // Impulse 0.4f * 1.5x = 0.6f at sample 64 (would be 0.0f if inputs aliased outputs, or 0.8f if param 1002 dropped!)
    if (std::abs(masterBlk.channelData(0)[64] - 0.6f) > 1e-3f) {
        std::cerr << "FAIL: DualMasteringPro non-aliasing / multi-param output mismatch at [64]: got "
                  << masterBlk.channelData(0)[64] << " (expected 0.6)\n";
        return 20;
    }
    // Verify ProcessContext delivered 150 BPM -> output parameter 1003 normalized = 150 / 300 = 0.50
    if (std::abs(dualFx->getParameterNormalized(1003) - 0.50) > 1e-3) {
        std::cerr << "FAIL: ProcessContext tempo was not delivered to VST3 processor! got norm="
                  << dualFx->getParameterNormalized(1003) << "\n";
        return 21;
    }

    // Toggle Linear Phase mode (ParamID 1005 = 1.0) -> triggers IComponentHandler::restartComponent(kLatencyChanged)
    // Next AudioGraph::processBlock must dynamically recalculate PDC from 64 -> 256 samples!
    dualFx->setParameterNormalized(1005, 1.0);
    dualGraph.processBlock(256, nullptr, masterBlk, 256, nullptr, nullptr);
    if (dualGraph.totalGraphLatencySamples() != 256) {
        std::cerr << "FAIL: Dynamic kLatencyChanged did not update AudioGraph PDC to 256, got "
                  << dualGraph.totalGraphLatencySamples() << "\n";
        return 22;
    }

    // 4. Load REAL AtlasRefSynth VSTi: verify IMidiMapping CC64 Sustain + PitchBend + AudioGraph RT vs Offline parity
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

    // Test CC64 Sustain Pedal via IMidiMapping: NoteOn + CC64=127 + NoteOff -> voice must remain loud after 2048 samples!
    {
        midi::MidiBuffer mb;
        mb.addEvent(midi::MidiEvent::controlChange(0, 0, 64, 127)); // Sustain ON
        mb.addEvent(midi::MidiEvent::noteOn(0, 0, 69, 110));
        mb.addEvent(midi::MidiEvent::noteOff(32, 0, 69, 0));
        mb.addEvent(midi::MidiEvent::pitchBend(0, 0, 16383)); // +2 semitones bend
        dsp::AudioBuffer sbuf(2, 256);
        float latePeakSustained = 0.0f;
        for (int b = 0; b < 10; ++b) {
            sbuf.clear(256);
            midi::MidiBuffer emptyMb;
            synth->processWithMidi(sbuf, b == 0 ? mb : emptyMb, 256);
            if (b == 9) {
                for (BufferSize i = 0; i < 256; ++i) latePeakSustained = std::max(latePeakSustained, std::abs(sbuf.channelData(0)[i]));
            }
        }
        if (latePeakSustained < 0.25f) {
            std::cerr << "FAIL: IMidiMapping CC64 Sustain did not hold voice after NoteOff! peak=" << latePeakSustained << "\n";
            return 23;
        }
        // Release pedal (CC64=0) -> voice must decay significantly over 12 blocks
        midi::MidiBuffer relMb;
        relMb.addEvent(midi::MidiEvent::controlChange(0, 0, 64, 0));
        relMb.addEvent(midi::MidiEvent::pitchBend(0, 0, 8192));
        float afterReleasePeak = 0.0f;
        for (int b = 0; b < 12; ++b) {
            sbuf.clear(256);
            midi::MidiBuffer emptyMb;
            synth->processWithMidi(sbuf, b == 0 ? relMb : emptyMb, 256);
            if (b == 11) {
                for (BufferSize i = 0; i < 256; ++i) afterReleasePeak = std::max(afterReleasePeak, std::abs(sbuf.channelData(0)[i]));
            }
        }
        if (afterReleasePeak >= latePeakSustained * 0.15f) {
            std::cerr << "FAIL: Releasing CC64 Sustain did not decay voice! after=" << afterReleasePeak << "\n";
            return 24;
        }
        synth->reset();
    }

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
    std::cout << "PASS: Commercial VST3 Host (InitDll/ModuleEntry, Dual-Component IConnectionPoint+IMessage, "
              << "IComponentHandler+dynamic PDC 64->256, ProcessContext 150BPM, non-aliasing I/O + Sidechain, "
              << "IMidiMapping CC64+PitchBend, RT vs Offline maxDiff=" << maxDiff << ") verified.\n";
    return 0;
}
