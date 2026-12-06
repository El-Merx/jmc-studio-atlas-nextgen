#include "atlas/dsp/processor.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

int main() {
    using namespace atlas;

    // Two tracks carry identical Dirac impulses at sample 100.
    // Track 0 has 0-sample latency; Track 1 has a 512-sample latency plugin.
    // Track 1 is phase-inverted (gain = -1.0f).
    // With sample-exact PDC, both impulses must arrive at sample (100 + 512 = 612)
    // and cancel to exact 0.0f across the entire buffer!
    constexpr SamplePos kTotalFrames = 2048;
    constexpr SamplePos kImpulsePos = 100;
    constexpr uint32_t kPluginLatency = 512;

    auto makeImpulseClip = [&]() {
        graph::AudioClip clip;
        clip.timelineStart = 0;
        clip.channels = 2;
        clip.samples.assign(2, std::vector<float>(static_cast<size_t>(kTotalFrames), 0.0f));
        clip.samples[0][static_cast<size_t>(kImpulsePos)] = 0.8f;
        clip.samples[1][static_cast<size_t>(kImpulsePos)] = 0.8f;
        return clip;
    };

    graph::AudioGraph graph;
    const size_t t0 = graph.addTrack("Dry Track (0 latency)");
    graph.track(t0).clips.push_back(makeImpulseClip());
    graph.track(t0).gainLinear = 1.0f;

    const size_t t1 = graph.addTrack("Delayed Track (512 latency, phase inverted)");
    graph.track(t1).clips.push_back(makeImpulseClip());
    graph.track(t1).inserts.push_back(std::make_shared<dsp::FixedLatencyProcessor>(kPluginLatency));
    graph.track(t1).gainLinear = -1.0f;

    // Also verify Section 5 rule: disabling inputMonitoring does NOT silence recorded clips
    graph.track(t0).inputMonitoring = false;
    graph.track(t1).inputMonitoring = false;

    const auto rendered = graph.renderOfflineToBuffer(0, kTotalFrames, 128);

    float maxResidual = 0.0f;
    for (ChannelCount c = 0; c < 2; ++c) {
        const float* ch = rendered.channelData(c);
        for (SamplePos i = 0; i < kTotalFrames; ++i) {
            const float a = std::fabs(ch[i]);
            if (a > maxResidual) {
                maxResidual = a;
            }
        }
    }

    if (graph.totalGraphLatencySamples() != kPluginLatency) {
        std::cerr << "FAIL: expected totalGraphLatencySamples=" << kPluginLatency
                  << ", got " << graph.totalGraphLatencySamples() << "\n";
        return 1;
    }

    if (maxResidual > 1e-6f) {
        std::cerr << "FAIL: PDC phase cancellation failed, maxResidual=" << maxResidual << "\n";
        return 1;
    }

    // Now mute Track 1 and verify Track 0's impulse appears at exact sample (kImpulsePos + kPluginLatency)
    graph.track(t1).mute = true;
    const auto track0Only = graph.renderOfflineToBuffer(0, kTotalFrames, 128);
    const float impulseAtExpected = track0Only.channelData(0)[kImpulsePos + kPluginLatency];
    if (std::fabs(impulseAtExpected - 0.8f) > 1e-5f) {
        std::cerr << "FAIL: Track 0 impulse not aligned at sample " << (kImpulsePos + kPluginLatency)
                  << " (got " << impulseAtExpected << ")\n";
        return 1;
    }

    std::cout << "PASS: PDC aligned parallel tracks (0 vs " << kPluginLatency
              << " samples) to exact 0-sample phase cancellation.\n";
    return 0;
}
