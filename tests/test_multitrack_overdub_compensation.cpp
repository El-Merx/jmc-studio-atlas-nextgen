#include "atlas/audio/loopback_sim_backend.hpp"
#include "atlas/core/multitrack_recorder.hpp"
#include "atlas/core/wav_reader.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

int main() {
    using namespace atlas;

    constexpr SampleRate kSr = 48000.0;
    constexpr BufferSize kBlock = 128;
    constexpr SamplePos kTotalFrames = 8192;
    constexpr uint32_t kSimDriverIn = 64;
    constexpr uint32_t kSimDriverOut = 64;
    constexpr uint32_t kExpectedRoundTrip = kSimDriverIn + kSimDriverOut + kBlock; // 256 samples
    constexpr SamplePos kImpulsePos = 500;

    // 1) Build initial Track 0 with a known Dirac impulse at sample 500
    graph::AudioGraph sessionGraph;
    const size_t t0 = sessionGraph.addTrack("Original Track 1");
    graph::AudioClip origClip;
    origClip.timelineStart = 0;
    origClip.channels = 2;
    origClip.samples.assign(2, std::vector<float>(static_cast<size_t>(kTotalFrames), 0.0f));
    origClip.samples[0][static_cast<size_t>(kImpulsePos)] = 0.75f;
    origClip.samples[1][static_cast<size_t>(kImpulsePos)] = 0.75f;
    sessionGraph.track(t0).clips.push_back(origClip);
    sessionGraph.prepare(kSr, kBlock);
    sessionGraph.reset();

    // 2) Record 8 simultaneous tracks (simulating multichannel UMC1820 overdub over Track 0)
    //    Channel 0 receives the loopback of Track 0 delayed by exact round-trip latency (256 samples).
    audio::LoopbackSimBackend backend(kSimDriverIn, kSimDriverOut, true);
    audio::AudioStreamConfig cfg;
    cfg.sampleRate = kSr;
    cfg.bufferSize = kBlock;
    cfg.inputChannels = 8;
    cfg.outputChannels = 8;

    core::MultitrackRecorder recorder(48000 * 4);
    std::vector<core::ArmedTrackSpec> armed;
    for (ChannelCount ch = 0; ch < 8; ++ch) {
        core::ArmedTrackSpec spec;
        spec.trackIndex = ch;
        spec.wavPath = "test_overdub_ch" + std::to_string(ch) + ".wav";
        spec.inputChannelStart = ch;
        spec.channelCount = 1;
        armed.push_back(spec);
    }

    if (!recorder.start(armed, static_cast<uint32_t>(kSr), 0, kExpectedRoundTrip)) {
        std::cerr << "FAIL: MultitrackRecorder failed to start.\n";
        return 1;
    }

    SamplePos pos = 0;
    dsp::AudioBuffer masterStereo(2, kBlock);
    backend.open(cfg, [&](const dsp::AudioBuffer& in, dsp::AudioBuffer& out, BufferSize n) {
        // Record all 8 incoming channels lock-free
        recorder.pushInputsRT(in, n);
        // Play back Track 0 on outputs 0..1 (looped back into inputs 0..1 after kExpectedRoundTrip samples)
        sessionGraph.processBlock(pos, nullptr, masterStereo, n, nullptr);
        std::copy_n(masterStereo.channelData(0), n, out.channelData(0));
        std::copy_n(masterStereo.channelData(1), n, out.channelData(1));
        pos += n;
    });

    while (pos < kTotalFrames) {
        backend.pumpOneBlockDeterministic();
    }
    backend.close();
    const auto takes = recorder.stop();

    if (takes.size() != 8) {
        std::cerr << "FAIL: Expected 8 recorded takes, got " << takes.size() << "\n";
        return 1;
    }

    for (const auto& take : takes) {
        if (take.droppedSamples != 0 || take.framesWritten != static_cast<uint64_t>(kTotalFrames)) {
            std::cerr << "FAIL: Track " << take.trackIndex << " dropped=" << take.droppedSamples
                      << " frames=" << take.framesWritten << "\n";
            return 1;
        }
    }

    // 3) Load Take 0 with automatic recording latency compensation and verify 0-sample alignment
    //    with the original impulse at kImpulsePos (500)!
    graph::AudioClip compensatedOverdub;
    if (!core::loadRecordedTakeAsClip(takes[0].wavPath, 0, takes[0].latencyCompensationSamples, compensatedOverdub)) {
        std::cerr << "FAIL: Failed to load recorded take WAV.\n";
        return 1;
    }

    SamplePos detectedPeakPos = -1;
    float maxVal = 0.0f;
    for (SamplePos i = 0; i < compensatedOverdub.lengthFrames(); ++i) {
        const float v = std::fabs(compensatedOverdub.samples[0][static_cast<size_t>(i)]);
        if (v > maxVal) {
            maxVal = v;
            detectedPeakPos = i;
        }
    }

    // Cleanup temporary WAVs
    for (const auto& take : takes) {
        std::remove(take.wavPath.c_str());
    }

    if (detectedPeakPos != kImpulsePos) {
        std::cerr << "FAIL: Overdub latency compensation misaligned! Expected impulse at sample "
                  << kImpulsePos << ", found at sample " << detectedPeakPos << "\n";
        return 1;
    }

    std::cout << "PASS: 8-track non-destructive multitrack recording + latency-compensated overdub "
              << "aligned to exact 0-sample error (sample " << detectedPeakPos << ").\n";
    return 0;
}
