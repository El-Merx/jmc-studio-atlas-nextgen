#include "atlas/core/rt_telemetry.hpp"
#include "atlas/dsp/processor.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <new>

namespace {
thread_local bool g_inRtAudioThread = false;
std::atomic<uint64_t> g_rtAllocCount{0};
} // namespace

void* operator new(std::size_t size) {
    if (g_inRtAudioThread) {
        g_rtAllocCount.fetch_add(1, std::memory_order_relaxed);
    }
    void* ptr = std::malloc(size == 0 ? 1 : size);
    if (!ptr) {
        throw std::bad_alloc();
    }
    return ptr;
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

int main() {
    using namespace atlas;

    constexpr SampleRate kSr = 48000.0;
    constexpr BufferSize kBlock = 128;

    graph::AudioGraph graph;
    const size_t t0 = graph.addTrack("Track 1");
    graph::AudioClip clip;
    clip.timelineStart = 0;
    clip.channels = 2;
    clip.samples.assign(2, std::vector<float>(4096, 0.25f));
    graph.track(t0).clips.push_back(std::move(clip));
    graph.track(t0).inserts.push_back(std::make_shared<dsp::OnePoleLowPassProcessor>(1500.0f));
    graph.track(t0).inserts.push_back(std::make_shared<dsp::FixedLatencyProcessor>(256));

    const size_t t1 = graph.addTrack("Track 2");
    graph.track(t1).inputMonitoring = true;
    graph.track(t1).inserts.push_back(std::make_shared<dsp::GainPanProcessor>());

    graph.prepare(kSr, kBlock);
    graph.reset();

    dsp::AudioBuffer liveIn(2, kBlock);
    dsp::AudioBuffer masterOut(2, kBlock);
    core::RtTelemetry telemetry;

    // Enter RT guard and run 100 blocks
    g_rtAllocCount.store(0, std::memory_order_release);
    g_inRtAudioThread = true;
    for (int i = 0; i < 100; ++i) {
        graph.processBlock(static_cast<SamplePos>(i) * kBlock, &liveIn, masterOut, kBlock, &telemetry);
    }
    g_inRtAudioThread = false;

    const uint64_t allocs = g_rtAllocCount.load(std::memory_order_acquire);
    if (allocs != 0) {
        std::cerr << "FAIL: detected " << allocs << " heap allocations inside AudioGraph::processBlock!\n";
        return 1;
    }

    std::cout << "PASS: AudioGraph::processBlock performed 0 heap allocations across 100 RT blocks.\n";
    return 0;
}
