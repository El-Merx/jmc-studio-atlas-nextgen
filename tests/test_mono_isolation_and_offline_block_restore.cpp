// Permanent regression tests for audit findings CRIT-05 (offline render must restore live
// block size) and CRIT-06 (mono input monitoring must not bleed adjacent physical input).
#include "atlas/dsp/audio_buffer.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <cmath>
#include <iostream>

int main() {
    using namespace atlas;
    constexpr SampleRate kSr = 48000.0;

    // CRIT-06: input ch0 = silence, ch1 = loud tone. Mono track on ch0 must output silence.
    {
        graph::AudioGraph g;
        const size_t t = g.addTrack("mono");
        g.track(t).inputMonitoring = true;
        g.track(t).inputChannelOffset = 0;
        g.track(t).recordChannels = 1;
        g.prepare(kSr, 512);
        dsp::AudioBuffer in(2, 512), out(2, 512);
        in.clear(512);
        for (BufferSize i = 0; i < 512; ++i) in.channelData(1)[i] = 0.8f;
        g.processBlock(0, &in, out, 512);
        float peak = 0.0f;
        for (int c = 0; c < 2; ++c)
            for (BufferSize i = 0; i < 512; ++i) peak = std::max(peak, std::fabs(out.channelData(c)[i]));
        if (peak > 1e-6f) { std::cerr << "FAIL CRIT-06: crosstalk peak=" << peak << "\n"; return 1; }

        // Stereo track on ch0/1 must still pass ch1 to R.
        g.track(t).recordChannels = 2;
        g.processBlock(0, &in, out, 512);
        float pr = 0.0f;
        for (BufferSize i = 0; i < 512; ++i) pr = std::max(pr, std::fabs(out.channelData(1)[i]));
        if (pr < 0.1f) { std::cerr << "FAIL: stereo monitoring lost R\n"; return 1; }
    }

    // CRIT-05: render offline with smaller block, then live 512 block must be safe (ASan-checked).
    {
        graph::AudioGraph g;
        const size_t t = g.addTrack("t");
        g.track(t).inputMonitoring = true;
        g.prepare(kSr, 512);
        (void)g.renderOfflineToBuffer(0, 4096, 256, 0);
        dsp::AudioBuffer in(2, 512), out(2, 512);
        for (BufferSize i = 0; i < 512; ++i) { in.channelData(0)[i] = 0.5f; in.channelData(1)[i] = 0.5f; }
        g.processBlock(0, &in, out, 512);
        if (std::fabs(out.channelData(0)[511]) < 0.1f) { std::cerr << "FAIL CRIT-05: live block after offline\n"; return 1; }
    }
    std::cout << "PASS\n";
    return 0;
}
