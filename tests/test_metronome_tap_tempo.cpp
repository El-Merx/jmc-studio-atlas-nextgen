#include "atlas/core/metronome.hpp"

#include <cmath>
#include <iostream>
#include <vector>

int main() {
    using namespace atlas;

    // 1) Verify Tap Tempo convergence and timeout reset
    core::TapTempo tap;
    // 120 BPM = 0.500 s between taps
    tap.tap(1.0);
    tap.tap(1.5);
    tap.tap(2.0);
    const double bpm120 = tap.tap(2.5);
    if (std::fabs(bpm120 - 120.0) > 0.01) {
        std::cerr << "FAIL: TapTempo expected 120.0 BPM, got " << bpm120 << "\n";
        return 1;
    }

    // Gap > 2.5s should reset history; next two taps at 150 BPM (0.400 s)
    tap.tap(6.0);
    const double bpm150 = tap.tap(6.4);
    if (std::fabs(bpm150 - 150.0) > 0.01) {
        std::cerr << "FAIL: TapTempo after timeout expected 150.0 BPM, got " << bpm150 << "\n";
        return 1;
    }

    // 2) Verify Pre-roll Count-In (1 bar of 4/4 @ 120 BPM @ 48 kHz = 96,000 samples)
    constexpr SampleRate kSr = 48000.0;
    constexpr BufferSize kBlock = 128;

    core::TempoMap map;
    map.setInitial(120.0, 4, 4); // 24,000 samples per beat, 96,000 per bar
    // Time signature change at sample 96,000 (bar 2): switch to 3/4 @ 120 BPM
    map.addChange(core::TimeSignatureChange{96000, 120.0, 3, 4});

    core::Metronome metro;
    metro.setTempoMap(map);
    metro.prepare(kSr);
    metro.setEnabled(true);
    metro.setGain(0.8f);
    metro.startCountIn(1, 0);

    if (metro.countInRemainingSamples() != 96000) {
        std::cerr << "FAIL: Expected 96000 count-in samples, got " << metro.countInRemainingSamples() << "\n";
        return 1;
    }

    dsp::AudioBuffer out(2, kBlock);
    SamplePos totalCountIn = 0;
    int clicksInCountIn = 0;
    bool prevNonZero = false;

    while (metro.isInCountIn()) {
        out.clear(kBlock);
        const BufferSize consumed = metro.processRT(0, out, kBlock);
        totalCountIn += consumed;
        for (BufferSize i = 0; i < consumed; ++i) {
            const bool active = std::fabs(out.channelData(0)[i]) > 0.05f;
            if (active && !prevNonZero) {
                ++clicksInCountIn;
            }
            prevNonZero = active;
        }
    }

    if (totalCountIn != 96000) {
        std::cerr << "FAIL: Consumed count-in samples mismatch: " << totalCountIn << "\n";
        return 1;
    }
    if (clicksInCountIn < 4) {
        std::cerr << "FAIL: Expected at least 4 clicks in 4/4 count-in, detected " << clicksInCountIn << "\n";
        return 1;
    }

    // 3) Verify meter change at sample 96,000 (4/4 -> 3/4)
    const auto& meterBar1 = map.entryAt(48000);
    const auto& meterBar2 = map.entryAt(96000);
    if (meterBar1.numerator != 4 || meterBar2.numerator != 3) {
        std::cerr << "FAIL: Time signature map transition failed.\n";
        return 1;
    }

    std::cout << "PASS: Metronome count-in (96000 samples, " << clicksInCountIn
              << " clicks), meter change (4/4 -> 3/4), and Tap Tempo (120 -> 150 BPM) verified.\n";
    return 0;
}
