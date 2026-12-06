#include "atlas/core/wav_reader.hpp"
#include "atlas/dsp/jmc_signal_fx.hpp"
#include "atlas/midi/builtin_instruments.hpp"
#include "atlas/video/unified_exporter.hpp"

#include <cmath>
#include <cstdio>
#include <iostream>
#include <memory>

int main() {
    using namespace atlas;

    // Build a realistic session with MIDI Piano + JMC Reverb + Master Limiter
    // and export via UnifiedMasterExporter (WAV path always verifiable without external ffmpeg)
    graph::AudioGraph graph;
    graph.setBpm(120.0);

    const size_t t0 = graph.addTrack("Piano VSTi");
    graph.track(t0).instrument = std::make_shared<midi::AtlasPianoInstrument>();
    graph.attachDefaultSignalFx(t0, true);
    graph.track(t0).inserts[5]->setBypassed(false); // Enable Reverb
    midi::MidiClip clip;
    clip.addNote(0, 480, 60, 110, 0);
    clip.addNote(0, 480, 64, 100, 0);
    graph.track(t0).midiClips.push_back(std::move(clip));

    graph.prepare(48000.0, 256);

    video::UnifiedExportSettings settings;
    settings.format = video::ExportFormat::WAV;
    settings.outputPath = "test_unified_master_export.wav";
    settings.rangeStartSample = 0;
    settings.rangeTotalSamples = 24000;
    settings.maxTailSamples = 48000;
    settings.audioBlockSize = 256;

    const auto res = video::UnifiedMasterExporter::exportSession(graph, {}, nullptr, settings);
    if (!res.success) {
        std::cerr << "FAIL: UnifiedMasterExporter WAV failed: " << res.errorMessage << "\n";
        return 1;
    }

    core::WavFileData wav;
    const bool okRead = core::readWavFloat(settings.outputPath, wav);
    std::remove(settings.outputPath.c_str());

    if (!okRead || wav.samples.size() != 2 || wav.samples[0].size() <= 24000) {
        std::cerr << "FAIL: Exported master WAV invalid or missing reverb tail.\n";
        return 1;
    }

    float peak = 0.0f;
    for (float s : wav.samples[0]) {
        if (std::fabs(s) > peak) peak = std::fabs(s);
    }
    if (peak < 0.05f) {
        std::cerr << "FAIL: Exported master WAV is silent.\n";
        return 1;
    }

    std::cout << "PASS: UnifiedMasterExporter rendered MIDI+VSTi+Reverb tail ("
              << wav.samples[0].size() << " frames, peak=" << peak << ") through unified AudioGraph.\n";
    return 0;
}
