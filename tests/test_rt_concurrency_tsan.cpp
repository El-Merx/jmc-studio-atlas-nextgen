#include "AtlasSessionController.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

using namespace atlas;

int main() {
    ui::AtlasSessionController ctrl;
    if (!ctrl.openAudioEngine("loopback", "loopback-sim-0", 48000.0, 256, 8, 8)) {
        std::cerr << "[FAIL] Could not open LoopbackSim engine for RT concurrency test\n";
        return 1;
    }
    if (!ctrl.openMidiInput("virtual:loopback")) {
        std::cerr << "[FAIL] Could not open virtual MIDI input\n";
        return 1;
    }

    ctrl.setMetronomeEnabled(true);
    ctrl.play();

    // Concurrently hammer RT-shared atomics, EQ/DeEsser biquads, TempoMap swaps,
    // MIDI lock-free ring, and ScopedMutation structural edits while RT audio thread runs.
    std::atomic<bool> stopUi{false};
    std::thread uiHammer([&]() {
        for (int iter = 0; iter < 60 && !stopUi.load(std::memory_order_relaxed); ++iter) {
            // 1. Atomic track parameters (RtParam<T>)
            if (ctrl.graph().trackCount() > 0) {
                auto& t0 = ctrl.graph().track(0);
                t0.gainLinear = 0.5f + 0.5f * static_cast<float>(iter % 3) * 0.25f;
                t0.pan = (iter % 2 == 0) ? -0.35f : 0.35f;
                t0.mute = (iter % 11 == 0);
                // 2. Atomic JMC SIGNAL FX parameters (ParametricEQ + DeEsser biquads)
                for (auto& fx : t0.inserts) {
                    if (!fx) continue;
                    fx->setBypassed(false);
                    if (fx->getParameterCount() > 0) {
                        fx->setParameterNormalized(0, static_cast<double>(iter % 10) / 10.0);
                    }
                    if (fx->getParameterCount() > 1) {
                        fx->setParameterNormalized(1, 0.3 + 0.05 * static_cast<double>(iter % 8));
                    }
                }
            }

            // 3. Double-buffered lock-free TempoMap swap (AudioGraph + Metronome)
            core::TempoMap tm;
            tm.clear();
            tm.addChange(core::TimeSignatureChange{0, 110.0 + static_cast<double>(iter % 30), 4, 4});
            tm.addChange(core::TimeSignatureChange{96000, 140.0 + static_cast<double>(iter % 20), 3, 4});
            ctrl.setTempoMap(tm);

            // 4. Lock-free live MIDI injection
            ctrl.midiInput().injectEvent(midi::MidiEvent::noteOn(0, 0, static_cast<uint8_t>(60 + (iter % 12)), 100));
            ctrl.midiInput().injectEvent(midi::MidiEvent::noteOff(0, 0, static_cast<uint8_t>(60 + (iter % 12))));

            // 5. Structural mutation (ScopedMutation seqlock/quiesce)
            if (iter % 15 == 0) {
                ctrl.addMidiNote(1, static_cast<int64_t>(iter) * 120, 240, 67, 90, 0);
            }
            if (iter == 30) {
                ctrl.addBus("TSan Aux", true, 0);
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
    });

    uiHammer.join();
    ctrl.stop();
    ctrl.closeAudioEngine();

    const uint64_t cbs = ctrl.telemetry().callbackCount.load(std::memory_order_relaxed);
    if (cbs < 10) {
        std::cerr << "[FAIL] Too few RT callbacks executed during concurrency torture: " << cbs << "\n";
        return 1;
    }

    std::cout << "[PASS] test_rt_concurrency_tsan (callbacks=" << cbs
              << ", xruns=" << ctrl.telemetry().xrunCount.load() << ")\n";
    return 0;
}
