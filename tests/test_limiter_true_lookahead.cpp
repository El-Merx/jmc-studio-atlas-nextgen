// MED-01: limiter gain must ramp down BEFORE the peak reaches the output (true lookahead),
// never exceed the ceiling, and report 64 samples of latency.
#include "atlas/dsp/audio_buffer.hpp"
#include "atlas/dsp/jmc_signal_fx.hpp"

#include <cmath>
#include <iostream>

int main() {
    using namespace atlas;
    dsp::LimiterProcessor lim(64);
    lim.setBypassed(false);
    lim.setParameters(-6.0f, 0.0f, 100.0f);
    lim.prepare(48000.0, 256, 2);
    const float ceil = std::pow(10.0f, -6.0f / 20.0f);
    constexpr int kN = 2048, kStep = 1024;
    dsp::AudioBuffer all(2, kN);
    float out[kN];
    for (int pos = 0; pos < kN; pos += 256) {
        dsp::AudioBuffer b(2, 256);
        for (int i = 0; i < 256; ++i) {
            const float v = (pos + i >= kStep) ? 1.5f : 0.4f;
            b.channelData(0)[i] = b.channelData(1)[i] = v;
        }
        lim.process(b, 256);
        for (int i = 0; i < 256; ++i) out[pos + i] = b.channelData(0)[i];
    }
    if (lim.getLatencySamples() != 64) { std::cerr << "FAIL latency\n"; return 1; }
    for (int i = 0; i < kN; ++i) if (std::fabs(out[i]) > ceil + 1e-6f) { std::cerr << "FAIL exceeds ceiling at " << i << " " << out[i] << "\n"; return 1; }
    // delayed 0.4 samples just before the step must already be attenuated by the ramp
    const float pre = out[kStep + 64 - 1];
    if (!(pre < 0.4f - 1e-3f)) { std::cerr << "FAIL: no pre-ramp (hard attack), pre=" << pre << "\n"; return 1; }
    // and monotonic non-increasing gain through the ramp
    for (int i = kStep + 64 - 63; i < kStep + 64; ++i) if (out[i] > out[i - 1] + 1e-6f) { std::cerr << "FAIL non-monotonic ramp\n"; return 1; }
    // far before the ramp, signal untouched
    if (std::fabs(out[kStep - 10] - 0.4f) > 1e-5f && std::fabs(out[kStep - 10]) > 1e-9f) { std::cerr << "FAIL: pre-step signal altered\n"; return 1; }
    std::cout << "PASS\n";
    return 0;
}
