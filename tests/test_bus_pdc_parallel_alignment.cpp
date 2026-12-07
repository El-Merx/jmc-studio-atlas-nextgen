// HIGH-04: a bus insert's latency must be compensated so the direct Track->Master path and the
// Aux-send path stay phase-aligned (parallel processing). Impulse direct + inverted impulse via bus
// send through a latency-reporting insert must cancel exactly.
#include "atlas/dsp/processor.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <cmath>
#include <iostream>
#include <memory>

int main() {
    using namespace atlas;
    constexpr SamplePos kN = 4096, kPos = 100;
    constexpr uint32_t kLat = 384;
    graph::AudioGraph g;
    const size_t t = g.addTrack("t");
    graph::AudioClip clip;
    clip.channels = 2;
    clip.samples.assign(2, std::vector<float>(kN, 0.0f));
    clip.samples[0][kPos] = clip.samples[1][kPos] = 0.5f;
    g.track(t).clips.push_back(clip);
    const size_t b = g.addBus("bus");
    g.bus(b).inserts.push_back(std::make_shared<dsp::FixedLatencyProcessor>(kLat));
    g.bus(b).gainLinear = -1.0f;                       // inverted wet path
    g.track(t).sends.push_back({b, 1.0f, false});       // post-fader send, unity
    const auto out = g.renderOfflineToBuffer(0, kN, 128);
    float maxRes = 0.0f;
    for (int c = 0; c < 2; ++c)
        for (SamplePos i = 0; i < kN; ++i) maxRes = std::max(maxRes, std::fabs(out.channelData(c)[i]));
    if (g.totalGraphLatencySamples() != kLat) { std::cerr << "FAIL latency report " << g.totalGraphLatencySamples() << "\n"; return 1; }
    if (maxRes > 1e-6f) { std::cerr << "FAIL: parallel bus path misaligned, residual=" << maxRes << "\n"; return 1; }
    std::cout << "PASS\n";
    return 0;
}
