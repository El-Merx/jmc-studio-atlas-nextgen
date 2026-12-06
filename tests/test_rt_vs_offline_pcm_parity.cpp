#include "atlas/dsp/processor.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

int main() {
    using namespace atlas;

    constexpr SampleRate kSr = 48000.0;
    constexpr SamplePos kFrames = 16384;
    constexpr BufferSize kRtBlock = 64;
    constexpr BufferSize kOfflineBlock = 256;

    auto makeClip = [&](double freq, float amp) {
        graph::AudioClip clip;
        clip.timelineStart = 0;
        clip.channels = 2;
        clip.samples.resize(2, std::vector<float>(static_cast<size_t>(kFrames), 0.0f));
        constexpr double kTwoPi = 6.28318530717958647692;
        for (SamplePos i = 0; i < kFrames; ++i) {
            const float s = amp * static_cast<float>(std::sin(kTwoPi * freq * static_cast<double>(i) / kSr));
            clip.samples[0][static_cast<size_t>(i)] = s;
            clip.samples[1][static_cast<size_t>(i)] = s * 0.8f;
        }
        return clip;
    };

    graph::AudioGraph graph;
    const size_t t0 = graph.addTrack("Track A");
    graph.track(t0).clips.push_back(makeClip(330.0, 0.4f));
    graph.track(t0).inserts.push_back(std::make_shared<dsp::OnePoleLowPassProcessor>(1200.0f));
    graph.track(t0).pan = -0.4f;

    const size_t t1 = graph.addTrack("Track B");
    graph.track(t1).clips.push_back(makeClip(550.0, 0.3f));
    graph.track(t1).inserts.push_back(std::make_shared<dsp::FixedLatencyProcessor>(192));
    graph.track(t1).pan = 0.35f;

    graph.addMasterInsert(std::make_shared<dsp::OnePoleLowPassProcessor>(6000.0f));

    // 1) Simulate Real-Time playback at 64-sample blocks
    graph.prepare(kSr, kRtBlock);
    graph.reset();

    dsp::AudioBuffer rtMaster(2, static_cast<BufferSize>(kFrames));
    dsp::AudioBuffer rtBlockOut(2, kRtBlock);
    for (SamplePos pos = 0; pos < kFrames; pos += kRtBlock) {
        const BufferSize n = static_cast<BufferSize>(std::min<SamplePos>(kRtBlock, kFrames - pos));
        graph.processBlock(pos, nullptr, rtBlockOut, n, nullptr);
        for (ChannelCount c = 0; c < 2; ++c) {
            std::copy_n(rtBlockOut.channelData(c), n, rtMaster.channelData(c) + pos);
        }
    }

    // 2) Render Offline Master at 256-sample blocks (different block size!)
    const auto offlineMaster = graph.renderOfflineToBuffer(0, kFrames, kOfflineBlock);

    // 3) Verify bit-exact PCM parity between RT (64) and Offline (256)
    double maxAbsDiff = 0.0;
    for (ChannelCount c = 0; c < 2; ++c) {
        const float* a = rtMaster.channelData(c);
        const float* b = offlineMaster.channelData(c);
        for (SamplePos i = 0; i < kFrames; ++i) {
            const double d = std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i]));
            if (d > maxAbsDiff) {
                maxAbsDiff = d;
            }
        }
    }

    if (maxAbsDiff > 1e-7) {
        std::cerr << "FAIL: RT vs Offline PCM mismatch, maxAbsDiff=" << maxAbsDiff << "\n";
        return 1;
    }

    std::cout << "PASS: RT (64-sample) vs Offline (256-sample) Master PCM parity verified (maxAbsDiff="
              << maxAbsDiff << ").\n";
    return 0;
}
