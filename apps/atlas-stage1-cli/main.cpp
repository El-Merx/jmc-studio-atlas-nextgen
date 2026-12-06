#include "atlas/audio/asio_backend.hpp"
#include "atlas/audio/loopback_measurer.hpp"
#include "atlas/audio/loopback_sim_backend.hpp"
#include "atlas/audio/wasapi_backend.hpp"
#include "atlas/core/disk_recorder.hpp"
#include "atlas/core/rt_telemetry.hpp"
#include "atlas/core/sample_clock.hpp"
#include "atlas/dsp/processor.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <memory>
#include <vector>

namespace {

atlas::graph::AudioClip generateSineClip(double freqHz,
                                         double sampleRate,
                                         atlas::SamplePos frames,
                                         float amplitude) {
    atlas::graph::AudioClip clip;
    clip.timelineStart = 0;
    clip.channels = 2;
    clip.samples.resize(2, std::vector<float>(static_cast<size_t>(frames), 0.0f));
    constexpr double kTwoPi = 6.28318530717958647692;
    for (atlas::SamplePos i = 0; i < frames; ++i) {
        const float s = amplitude * static_cast<float>(std::sin(kTwoPi * freqHz * static_cast<double>(i) / sampleRate));
        clip.samples[0][static_cast<size_t>(i)] = s;
        clip.samples[1][static_cast<size_t>(i)] = s;
    }
    return clip;
}

} // namespace

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

int main() {
    using namespace atlas;
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif

    std::cout << "=================================================================\n";
    std::cout << " JMC Studio ATLAS (Next-Gen) — Stage 0/1 Architecture Prototype\n";
    std::cout << "=================================================================\n\n";

    // 1. Report available backends
    audio::WasapiBackend wasapi(true);
    audio::AsioBackend asio;
    audio::LoopbackSimBackend simBackend(64, 64, true);

    std::cout << "[Backends]\n";
    std::cout << "  - " << asio.backendName() << " | devices: " << asio.enumerateDevices().size() << "\n";
    std::cout << "  - " << wasapi.backendName() << " | devices: " << wasapi.enumerateDevices().size() << "\n";
    std::cout << "  - " << simBackend.backendName() << " | devices: " << simBackend.enumerateDevices().size() << "\n\n";

    // 2. Measure round-trip loopback latency via Dirac impulse
    constexpr SampleRate kSampleRate = 48000.0;
    constexpr BufferSize kBlockSize = 128;

    audio::AudioStreamConfig cfg;
    cfg.deviceId = "atlas-sim-umc1820-loopback";
    cfg.sampleRate = kSampleRate;
    cfg.bufferSize = kBlockSize;
    cfg.inputChannels = 2;
    cfg.outputChannels = 2;

    audio::LoopbackLatencyMeasurer measurer;
    measurer.arm(kSampleRate, 0.25f, 8192);

    simBackend.open(cfg, [&](const dsp::AudioBuffer& in, dsp::AudioBuffer& out, BufferSize n) {
        measurer.processRT(in, out, n);
    });

    for (int block = 0; block < 32 && !measurer.isFinished(); ++block) {
        simBackend.pumpOneBlockDeterministic();
    }
    simBackend.close();

    const auto lbResult = measurer.result();
    const auto breakdown = simBackend.latencyBreakdown(512);

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "[Latency Breakdown @ " << kSampleRate << " Hz, buffer " << kBlockSize << " samples]\n";
    std::cout << "  Driver In + Out : " << (breakdown.driverInputSamples + breakdown.driverOutputSamples)
              << " samples (" << breakdown.driverRoundTripMs() << " ms)\n";
    std::cout << "  Engine Buffer   : " << breakdown.engineBufferSamples
              << " samples (" << breakdown.engineMs() << " ms)\n";
    std::cout << "  Plugin PDC (ex) : " << breakdown.pluginPdcSamples
              << " samples (" << breakdown.pluginPdcMs() << " ms)\n";
    std::cout << "  Loopback Impulse: "
              << (lbResult.detected ? "DETECTED" : "NOT DETECTED") << " -> "
              << lbResult.measuredRoundTripSamples << " samples ("
              << lbResult.measuredRoundTripMs << " ms)\n\n";

    // 3. Build Unified AudioGraph (2 tracks with asymmetric PDC + stateful DSP + master FX)
    constexpr SamplePos kSessionFrames = 48000; // 1.0 second
    graph::AudioGraph graph;

    const size_t t0 = graph.addTrack("Lead Synth (0-sample FX)");
    graph.track(t0).clips.push_back(generateSineClip(440.0, kSampleRate, kSessionFrames, 0.35f));
    graph.track(t0).inserts.push_back(std::make_shared<dsp::OnePoleLowPassProcessor>(1800.0f));
    graph.track(t0).pan = -0.25f;

    const size_t t1 = graph.addTrack("Bass Pad (512-sample PDC FX)");
    graph.track(t1).clips.push_back(generateSineClip(220.0, kSampleRate, kSessionFrames, 0.35f));
    graph.track(t1).inserts.push_back(std::make_shared<dsp::FixedLatencyProcessor>(512));
    graph.track(t1).pan = 0.25f;

    graph.addMasterInsert(std::make_shared<dsp::GainPanProcessor>());
    graph.prepare(kSampleRate, kBlockSize);
    graph.reset();

    std::cout << "[Unified Graph & PDC]\n";
    std::cout << "  Track 0 reported latency : " << graph.track(t0).reportedInsertLatency
              << " samples | applied PDC: " << graph.track(t0).appliedPdcDelay << " samples\n";
    std::cout << "  Track 1 reported latency : " << graph.track(t1).reportedInsertLatency
              << " samples | applied PDC: " << graph.track(t1).appliedPdcDelay << " samples\n";
    std::cout << "  Total Graph PDC Latency  : " << graph.totalGraphLatencySamples() << " samples\n\n";

    // 4. Real-Time capture + Lock-Free DiskRecorder + Telemetry
    core::SampleClock clock;
    clock.configure(kSampleRate, 120.0, 4, 4);
    clock.setPosition(0);
    clock.setTransportState(core::TransportState::Recording);

    core::RtTelemetry telemetry;
    core::DiskRecorder recorder(48000 * 4);
    const std::string rtWavPath = "atlas_stage1_rt_capture.wav";
    const std::string offlineWavPath = "atlas_stage1_offline_master.wav";

    recorder.start(rtWavPath, static_cast<uint32_t>(kSampleRate), 2);

    dsp::AudioBuffer rtCaptured(2, static_cast<BufferSize>(kSessionFrames));
    dsp::AudioBuffer blockOut(2, kBlockSize);
    std::vector<float> interleavedScratch(static_cast<size_t>(kBlockSize) * 2, 0.0f);

    const uint64_t budgetUs = static_cast<uint64_t>((1e6 * kBlockSize) / kSampleRate);

    SamplePos pos = 0;
    while (pos < kSessionFrames) {
        const BufferSize n = static_cast<BufferSize>(std::min<SamplePos>(kBlockSize, kSessionFrames - pos));
        const auto tStart = std::chrono::steady_clock::now();

        graph.processBlock(pos, nullptr, blockOut, n, &telemetry);

        const float* l = blockOut.channelData(0);
        const float* r = blockOut.channelData(1);
        for (BufferSize i = 0; i < n; ++i) {
            rtCaptured.channelData(0)[pos + i] = l[i];
            rtCaptured.channelData(1)[pos + i] = r[i];
            interleavedScratch[static_cast<size_t>(i) * 2] = l[i];
            interleavedScratch[static_cast<size_t>(i) * 2 + 1] = r[i];
        }
        recorder.pushInterleavedRT(interleavedScratch.data(), static_cast<size_t>(n) * 2);
        clock.advance(n);

        const auto tEnd = std::chrono::steady_clock::now();
        const uint64_t durUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(tEnd - tStart).count());
        telemetry.recordCallbackDuration(durUs, budgetUs);
        pos += n;
    }
    recorder.stop();

    // 5. Offline Master Render via the EXACT same graph + PCM parity verification
    const auto offlineCaptured = graph.renderOfflineToBuffer(0, kSessionFrames, kBlockSize);
    graph.renderOfflineToWav(offlineWavPath, 0, kSessionFrames, kBlockSize);

    double maxAbsDiff = 0.0;
    double sumSqDiff = 0.0;
    for (ChannelCount c = 0; c < 2; ++c) {
        const float* a = rtCaptured.channelData(c);
        const float* b = offlineCaptured.channelData(c);
        for (SamplePos i = 0; i < kSessionFrames; ++i) {
            const double d = std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i]));
            if (d > maxAbsDiff) {
                maxAbsDiff = d;
            }
            sumSqDiff += d * d;
        }
    }
    const double rmsDiff = std::sqrt(sumSqDiff / static_cast<double>(kSessionFrames * 2));

    std::cout << "[Real-Time Telemetry & Non-Destructive Recorder]\n";
    std::cout << "  Callbacks executed : " << telemetry.callbackCount.load() << "\n";
    std::cout << "  XRuns              : " << telemetry.xrunCount.load() << "\n";
    std::cout << "  Clipping samples   : " << telemetry.clippingSampleCount.load() << "\n";
    std::cout << "  Max callback time  : " << telemetry.maxCallbackUs.load()
              << " us (budget: " << budgetUs << " us)\n";
    std::cout << "  Disk dropped smpls : " << recorder.droppedSamples() << "\n";
    std::cout << "  WAV frames written : " << recorder.framesWritten() << " -> " << rtWavPath << "\n\n";

    std::cout << "[Unified Master Export PCM Parity (RT vs Offline)]\n";
    std::cout << "  Max abs sample diff: " << std::scientific << maxAbsDiff << "\n";
    std::cout << "  RMS sample diff    : " << rmsDiff << "\n";
    std::cout << "  Offline Master WAV : " << offlineWavPath << "\n";
    std::cout << "  Status             : " << (maxAbsDiff == 0.0 ? "PASS (BIT-EXACT)" : "FAIL") << "\n";

    return (lbResult.detected && maxAbsDiff == 0.0 && recorder.droppedSamples() == 0) ? 0 : 1;
}
