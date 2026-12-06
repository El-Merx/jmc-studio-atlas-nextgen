#include "atlas/dsp/jmc_signal_fx.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <new>

namespace {
thread_local bool g_inRtDsp = false;
std::atomic<uint64_t> g_rtDspAllocs{0};
} // namespace

void* operator new(std::size_t size) {
    if (g_inRtDsp) g_rtDspAllocs.fetch_add(1, std::memory_order_relaxed);
    void* p = std::malloc(size == 0 ? 1 : size);
    if (!p) throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

int main() {
    using namespace atlas;
    using namespace atlas::dsp;

    constexpr SampleRate kSr = 48000.0;
    constexpr BufferSize kBlock = 256;

    // 1) Verify default JMC SIGNAL FX chain has all 7 effects initially bypassed
    auto chain = createDefaultJmcSignalFxChain(true);
    if (chain.size() != 7) {
        std::cerr << "FAIL: Expected 7 JMC SIGNAL FX processors, got " << chain.size() << "\n";
        return 1;
    }
    for (const auto& fx : chain) {
        if (!fx->isBypassed()) {
            std::cerr << "FAIL: Effect " << fx->name() << " should be bypassed by default.\n";
            return 1;
        }
        fx->prepare(kSr, kBlock, 2);
        fx->setBypassed(false);
    }

    // 2) Verify Limiter brickwall ceiling (-1.0 dBFS ~= 0.89125) and PDC lookahead (64 samples)
    auto limiter = std::dynamic_pointer_cast<LimiterProcessor>(chain[6]);
    limiter->applyPreset("Transparent -1 dBTP");
    limiter->setParameters(-1.0f, 12.0f, 50.0f); // +12 dB drive into -1 dB ceiling
    if (limiter->getLatencySamples() != 64) {
        std::cerr << "FAIL: Limiter should report 64 samples lookahead latency.\n";
        return 1;
    }

    AudioBuffer hotBuf(2, kBlock);
    for (BufferSize i = 0; i < kBlock; ++i) {
        const float s = 0.8f * std::sin(0.1f * static_cast<float>(i));
        hotBuf.channelData(0)[i] = s;
        hotBuf.channelData(1)[i] = s;
    }
    limiter->process(hotBuf, kBlock);
    uint64_t clipped = 0;
    const float peakAfterLim = hotBuf.peakAmplitude(0, kBlock, clipped);
    const float expectedCeiling = std::pow(10.0f, -1.0f / 20.0f) + 1e-4f;
    if (peakAfterLim > expectedCeiling) {
        std::cerr << "FAIL: Limiter exceeded -1 dBFS ceiling: peak=" << peakAfterLim << "\n";
        return 1;
    }

    // 3) Verify Compressor gain reduction above threshold
    auto comp = std::dynamic_pointer_cast<CompressorProcessor>(chain[3]);
    comp->applyPreset("Drum Punch");
    AudioBuffer loudBuf(2, kBlock);
    for (BufferSize i = 0; i < kBlock; ++i) {
        loudBuf.channelData(0)[i] = 0.9f;
        loudBuf.channelData(1)[i] = 0.9f;
    }
    comp->process(loudBuf, kBlock);
    if (comp->gainReductionDb() >= -1.0f) {
        std::cerr << "FAIL: Compressor did not apply expected gain reduction (gr=" << comp->gainReductionDb() << ")\n";
        return 1;
    }

    // 4) Verify all 7 effects run in RT with ZERO heap allocations
    AudioBuffer testBuf(2, kBlock);
    for (BufferSize i = 0; i < kBlock; ++i) {
        testBuf.channelData(0)[i] = 0.25f * std::sin(0.2f * static_cast<float>(i));
        testBuf.channelData(1)[i] = 0.25f * std::cos(0.2f * static_cast<float>(i));
    }

    g_rtDspAllocs.store(0, std::memory_order_release);
    g_inRtDsp = true;
    for (int iter = 0; iter < 50; ++iter) {
        for (auto& fx : chain) {
            fx->process(testBuf, kBlock);
        }
    }
    g_inRtDsp = false;

    if (g_rtDspAllocs.load() != 0) {
        std::cerr << "FAIL: Detected " << g_rtDspAllocs.load() << " heap allocations across 7 JMC SIGNAL FX!\n";
        return 1;
    }

    std::cout << "PASS: All 7 JMC SIGNAL FX verified (default bypassed, real DSP processing, 64-sample Limiter PDC, 0 RT heap allocs).\n";
    return 0;
}
