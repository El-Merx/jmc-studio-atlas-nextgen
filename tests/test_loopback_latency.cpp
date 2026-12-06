#include "atlas/audio/loopback_measurer.hpp"
#include "atlas/audio/loopback_sim_backend.hpp"

#include <iostream>

int main() {
    using namespace atlas;

    constexpr SampleRate kSr = 48000.0;
    constexpr BufferSize kBlock = 128;
    constexpr uint32_t kSimDriverIn = 73;
    constexpr uint32_t kSimDriverOut = 89;
    constexpr uint32_t kExpectedRoundTrip = kSimDriverIn + kSimDriverOut + kBlock; // 290 samples

    audio::LoopbackSimBackend backend(kSimDriverIn, kSimDriverOut, true);
    audio::LoopbackLatencyMeasurer measurer;
    measurer.arm(kSr, 0.25f, 4096);

    audio::AudioStreamConfig cfg;
    cfg.sampleRate = kSr;
    cfg.bufferSize = kBlock;
    cfg.inputChannels = 2;
    cfg.outputChannels = 2;

    if (!backend.open(cfg, [&](const dsp::AudioBuffer& in, dsp::AudioBuffer& out, BufferSize n) {
            measurer.processRT(in, out, n);
        })) {
        std::cerr << "FAIL: could not open LoopbackSimBackend.\n";
        return 1;
    }

    for (int i = 0; i < 32 && !measurer.isFinished(); ++i) {
        backend.pumpOneBlockDeterministic();
    }
    backend.close();

    const auto res = measurer.result();
    const auto breakdown = backend.latencyBreakdown(0);

    if (!res.detected) {
        std::cerr << "FAIL: loopback impulse was not detected.\n";
        return 1;
    }

    if (res.measuredRoundTripSamples != kExpectedRoundTrip) {
        std::cerr << "FAIL: expected " << kExpectedRoundTrip
                  << " samples, measured " << res.measuredRoundTripSamples << " samples.\n";
        return 1;
    }

    if (breakdown.totalRoundTripSamples() != kExpectedRoundTrip) {
        std::cerr << "FAIL: latencyBreakdown mismatch: expected " << kExpectedRoundTrip
                  << ", got " << breakdown.totalRoundTripSamples() << "\n";
        return 1;
    }

    std::cout << "PASS: Loopback impulse accurately measured " << res.measuredRoundTripSamples
              << " samples (" << res.measuredRoundTripMs << " ms).\n";
    return 0;
}
