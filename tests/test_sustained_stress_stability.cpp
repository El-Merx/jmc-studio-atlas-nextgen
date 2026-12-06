#include "atlas/core/metronome.hpp"
#include "atlas/core/multitrack_recorder.hpp"
#include "atlas/core/resource_monitor.hpp"
#include "atlas/core/rt_telemetry.hpp"
#include "atlas/core/sample_clock.hpp"
#include "atlas/dsp/processor.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace {
thread_local bool g_inRtCallback = false;
std::atomic<uint64_t> g_rtHeapAllocs{0};
} // namespace

void* operator new(std::size_t size) {
    if (g_inRtCallback) {
        g_rtHeapAllocs.fetch_add(1, std::memory_order_relaxed);
    }
    void* ptr = std::malloc(size == 0 ? 1 : size);
    if (!ptr) throw std::bad_alloc();
    return ptr;
}

void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }

int main() {
    using namespace atlas;

    // Sustained 60-second simulated session at the validated recommended config (48 kHz / 256 samples):
    //   2,880,000 samples = 11,250 consecutive RT callbacks (budget = 5333 us)
    //   8 concurrent tracks (stateful DSP + asymmetric PDC + live monitoring + metronome)
    //   8-track simultaneous lock-free non-destructive WAV disk recording!
    constexpr SampleRate kSr = 48000.0;
    constexpr BufferSize kBlock = 256;
    constexpr SamplePos kSessionFrames = 48000 * 60; // 60 seconds
    constexpr uint64_t kBudgetUs = static_cast<uint64_t>((1e6 * kBlock) / kSr); // 5333 us

    graph::AudioGraph graph;
    for (int t = 0; t < 8; ++t) {
        const size_t tid = graph.addTrack("Stress Track " + std::to_string(t + 1));
        graph.track(tid).inputChannelOffset = static_cast<ChannelCount>(t);
        graph.track(tid).inputMonitoring = (t < 4);
        graph.track(tid).gainLinear = 0.2f;
        graph.track(tid).pan = -0.7f + 0.2f * static_cast<float>(t);
        graph.track(tid).inserts.push_back(std::make_shared<dsp::OnePoleLowPassProcessor>(1500.0f + t * 400.0f));
        if (t % 2 == 1) {
            graph.track(tid).inserts.push_back(std::make_shared<dsp::FixedLatencyProcessor>(static_cast<uint32_t>(64 * t)));
        }
    }
    graph.addMasterInsert(std::make_shared<dsp::GainPanProcessor>());
    graph.prepare(kSr, kBlock);
    graph.reset();

    core::Metronome metro;
    core::TempoMap map;
    map.setInitial(128.0, 4, 4);
    metro.setTempoMap(map);
    metro.prepare(kSr);
    metro.setEnabled(true);
    metro.setGain(0.3f);

    // 8-track concurrent lock-free disk recorder (6-second ring per track for ~100x faster-than-RT CI bursts)
    core::MultitrackRecorder recorder(48000 * 6);
    std::vector<core::ArmedTrackSpec> armed;
    for (ChannelCount ch = 0; ch < 8; ++ch) {
        core::ArmedTrackSpec spec;
        spec.trackIndex = ch;
        spec.wavPath = "stress_60s_track_" + std::to_string(ch) + ".wav";
        spec.inputChannelStart = ch;
        spec.channelCount = 1;
        armed.push_back(spec);
    }

    if (!recorder.start(armed, static_cast<uint32_t>(kSr), 0, 128)) {
        std::cerr << "FAIL: Could not start 8-track stress recorder.\n";
        return 1;
    }

    dsp::AudioBuffer liveIn(8, kBlock);
    dsp::AudioBuffer masterOut(2, kBlock);
    for (ChannelCount c = 0; c < 8; ++c) {
        for (BufferSize i = 0; i < kBlock; ++i) {
            liveIn.channelData(c)[i] = 0.1f * std::sin(0.05f * static_cast<float>(i + c * 7));
        }
    }

    core::SampleClock clock;
    clock.configure(kSr, 128.0, 4, 4);
    core::RtTelemetry telemetry;
    core::ResourceMonitor resMon;
    const auto ramBefore = resMon.sample();

    g_rtHeapAllocs.store(0, std::memory_order_release);

    SamplePos pos = 0;
    while (pos < kSessionFrames) {
        // Pace the ~100x faster-than-realtime test burst every 256 callbacks so shared CI virtual
        // disks can flush 92 MB across 8 simultaneous WAV files (real-time is only 1.53 MB/s).
        if ((pos / kBlock) % 256 == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        const auto t0 = std::chrono::steady_clock::now();
        g_inRtCallback = true;

        const size_t dropped = recorder.pushInputsRT(liveIn, kBlock);
        if (dropped > 0) {
            telemetry.diskDropSampleCount.fetch_add(dropped, std::memory_order_relaxed);
        }
        graph.processBlock(pos, &liveIn, masterOut, kBlock, &telemetry);
        metro.processRT(pos, masterOut, kBlock);
        clock.advance(kBlock);

        g_inRtCallback = false;
        const auto t1 = std::chrono::steady_clock::now();

        const uint64_t durUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        telemetry.recordCallbackDuration(durUs, kBudgetUs);
        pos += kBlock;
    }

    const auto takes = recorder.stop();
    const auto ramAfter = resMon.sample();

    // Cleanup temporary stress WAV files
    for (const auto& take : takes) {
        std::remove(take.wavPath.c_str());
    }

    const uint64_t allocs = g_rtHeapAllocs.load(std::memory_order_acquire);
    const uint64_t xruns = telemetry.xrunCount.load(std::memory_order_acquire);
    const uint64_t drops = telemetry.diskDropSampleCount.load(std::memory_order_acquire);

    std::cout << std::fixed << std::setprecision(2);
    std::cout << "[60s Sustained 8-Track Stress Test @ 48 kHz / 256 samples]\n"
              << "  Callbacks executed : " << telemetry.callbackCount.load() << "\n"
              << "  RT Heap Allocs     : " << allocs << "\n"
              << "  XRuns (> " << kBudgetUs << " us)  : " << xruns << "\n"
              << "  Disk Dropped Smpls : " << drops << "\n"
              << "  Callback Min/Avg/P99/Max (us): "
              << telemetry.minCallbackUs.load() << " / "
              << telemetry.avgCallbackUs() << " / "
              << telemetry.percentileCallbackUs(0.99) << " / "
              << telemetry.maxCallbackUs.load() << "\n"
              << "  DSP Load Avg       : " << telemetry.dspLoadPercent() << " %\n"
              << "  RAM Before / After : " << ramBefore.residentMemoryMB << " MB -> "
              << ramAfter.residentMemoryMB << " MB (Peak: " << ramAfter.peakMemoryMB << " MB)\n";

    if (allocs != 0) {
        std::cerr << "FAIL: Detected " << allocs << " heap allocations in RT callback!\n";
        return 1;
    }
    if (xruns != 0) {
        std::cerr << "FAIL: Detected " << xruns << " XRuns during 60s stress run!\n";
        return 1;
    }
    if (drops != 0) {
        std::cerr << "FAIL: Detected " << drops << " dropped disk samples during 8-track stress run!\n";
        return 1;
    }

    std::cout << "PASS: 60s 8-track sustained stress test passed with 0 allocs, 0 XRuns, 0 disk drops.\n";
    return 0;
}
