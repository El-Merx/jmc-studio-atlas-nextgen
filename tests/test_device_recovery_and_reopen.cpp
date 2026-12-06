#include "atlas/audio/loopback_sim_backend.hpp"
#include "atlas/core/rt_telemetry.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

int main() {
    using namespace atlas;

    audio::LoopbackSimBackend backend(64, 64, true);
    audio::AudioStreamConfig cfg;
    cfg.sampleRate = 48000.0;
    cfg.bufferSize = audio::kRecommendedDefaultBufferSize; // 256 samples
    cfg.inputChannels = 8;
    cfg.outputChannels = 2;

    if (cfg.bufferSize != 256) {
        std::cerr << "FAIL: Recommended default buffer size must be 256.\n";
        return 1;
    }

    // Verify 5 consecutive open -> start -> run -> stop -> close recovery cycles
    constexpr int kCycles = 5;
    for (int cycle = 1; cycle <= kCycles; ++cycle) {
        core::RtTelemetry tel;
        if (!backend.open(cfg, [&](const dsp::AudioBuffer&, dsp::AudioBuffer& out, BufferSize n) {
                const auto t0 = std::chrono::steady_clock::now();
                out.clear(n);
                const auto t1 = std::chrono::steady_clock::now();
                const uint64_t dur = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
                tel.recordCallbackDuration(dur, 5333);
            })) {
            std::cerr << "FAIL: Backend open failed on recovery cycle " << cycle << "\n";
            return 1;
        }
        if (!backend.start()) {
            std::cerr << "FAIL: Backend start failed on recovery cycle " << cycle << "\n";
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        backend.stop();
        backend.close();

        if (backend.isRunning() || tel.callbackCount.load() == 0) {
            std::cerr << "FAIL: Backend recovery cycle " << cycle << " produced 0 callbacks or stayed running.\n";
            return 1;
        }
    }

    std::cout << "PASS: Device recovery verified across " << kCycles
              << " consecutive open/start/stop/close cycles at 256-sample default.\n";
    return 0;
}
