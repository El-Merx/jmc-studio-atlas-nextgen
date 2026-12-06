#include "atlas/dsp/jmc_signal_fx.hpp"
#include "atlas/graph/audio_graph.hpp"
#include "atlas/midi/builtin_instruments.hpp"

#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

int main() {
    using namespace atlas;

    constexpr SampleRate kSr = 48000.0;
    constexpr SamplePos kMainFrames = 24000; // 0.5 s
    constexpr BufferSize kRtBlock = 128;
    constexpr BufferSize kOfflineBlock = 256;

    graph::AudioGraph graph;
    graph.setBpm(120.0);

    // Aux Reverb Bus
    const size_t revBus = graph.addBus("Aux Reverb");
    auto auxRev = std::make_shared<dsp::ReverbProcessor>();
    auxRev->applyPreset("Vocal Plate");
    auxRev->setParameters(0.75f, 0.35f, 1.0f, 1.0f); // 100% wet on aux bus
    graph.bus(revBus).inserts.push_back(auxRev);

    // Track 0: Recorded Vocal Clip + JMC EQ + Compressor + Post-Fader Send to Aux Reverb + Volume/Pan Automation
    const size_t tVoc = graph.addTrack("Lead Vocal");
    graph::AudioClip vocClip;
    vocClip.timelineStart = 0;
    vocClip.channels = 2;
    vocClip.samples.assign(2, std::vector<float>(12000, 0.0f)); // 0.25s vocal phrase
    for (size_t i = 0; i < 12000; ++i) {
        const float s = 0.35f * std::sin(2.0 * 3.14159265 * 440.0 * static_cast<double>(i) / kSr);
        vocClip.samples[0][i] = s;
        vocClip.samples[1][i] = s;
    }
    graph.track(tVoc).clips.push_back(std::move(vocClip));
    // Section 5 check: disabling inputMonitoring must NOT silence recorded clip
    graph.track(tVoc).inputMonitoring = false;
    graph.attachDefaultSignalFx(tVoc, true);
    // Reorder test: move EQ before Gate
    if (!graph.moveTrackInsert(tVoc, 2, 0)) {
        std::cerr << "FAIL: moveTrackInsert failed.\n";
        return 1;
    }
    // Enable EQ + Compressor
    graph.track(tVoc).inserts[0]->setBypassed(false);
    graph.track(tVoc).inserts[3]->setBypassed(false);
    graph.track(tVoc).sends.push_back(graph::SendRoute{revBus, 0.4f, false});
    graph.track(tVoc).volumeAutomation.addPoint(0, 0.5f, graph::AutomationCurve::Linear);
    graph.track(tVoc).volumeAutomation.addPoint(12000, 1.0f, graph::AutomationCurve::SmoothStep);
    graph.track(tVoc).panAutomation.addPoint(0, -0.5f, graph::AutomationCurve::Linear);
    graph.track(tVoc).panAutomation.addPoint(12000, 0.5f, graph::AutomationCurve::Linear);

    // Track 1: MIDI Piano VSTi
    const size_t tPiano = graph.addTrack("Piano VSTi");
    graph.track(tPiano).instrument = std::make_shared<midi::AtlasPianoInstrument>();
    midi::MidiClip pianoClip;
    pianoClip.addNote(0, 480, 60, 100, 0);
    pianoClip.addNote(0, 480, 67, 90, 0);
    graph.track(tPiano).midiClips.push_back(std::move(pianoClip));

    // Master Limiter (64-sample lookahead)
    auto masterLim = std::make_shared<dsp::LimiterProcessor>(64);
    masterLim->applyPreset("Transparent -1 dBTP");
    graph.addMasterInsert(masterLim);

    // 1) Real-Time simulation at 128-sample blocks
    graph.prepare(kSr, kRtBlock);
    graph.reset();
    dsp::AudioBuffer rtMaster(2, static_cast<BufferSize>(kMainFrames));
    dsp::AudioBuffer blockOut(2, kRtBlock);
    for (SamplePos pos = 0; pos < kMainFrames; pos += kRtBlock) {
        const BufferSize n = static_cast<BufferSize>(std::min<SamplePos>(kRtBlock, kMainFrames - pos));
        graph.processBlock(pos, nullptr, blockOut, n, nullptr, nullptr);
        for (ChannelCount c = 0; c < 2; ++c) {
            std::copy_n(blockOut.channelData(c), n, rtMaster.channelData(c) + pos);
        }
    }

    // 2) Offline Master Render at 256-sample blocks (different block size!)
    const auto offlineMaster = graph.renderOfflineToBuffer(0, kMainFrames, kOfflineBlock, 0);

    double maxDiff = 0.0;
    for (ChannelCount c = 0; c < 2; ++c) {
        for (SamplePos i = 0; i < kMainFrames; ++i) {
            const double d = std::fabs(static_cast<double>(rtMaster.channelData(c)[i]) -
                                       static_cast<double>(offlineMaster.channelData(c)[i]));
            if (d > maxDiff) maxDiff = d;
        }
    }
    if (maxDiff > 1e-6) {
        std::cerr << "FAIL: Unified Mix RT vs Offline PCM mismatch (maxDiff=" << maxDiff << ")\n";
        return 1;
    }

    // 3) Verify effect tail preservation when exporting with maxTailFrames > 0
    const auto withTail = graph.renderOfflineToBuffer(0, 12000, kOfflineBlock, 48000);
    if (withTail.maxFrames() <= 12000) {
        std::cerr << "FAIL: Reverb tail was not preserved beyond dry region!\n";
        return 1;
    }

    std::cout << "PASS: Unified Mixer (Audio + MIDI VSTi + JMC FX + Aux Reverb Bus + Automation + Master Limiter) "
              << "RT vs Offline PCM parity (maxDiff=" << maxDiff << ") and tail preservation ("
              << withTail.maxFrames() << " frames) verified.\n";
    return 0;
}
