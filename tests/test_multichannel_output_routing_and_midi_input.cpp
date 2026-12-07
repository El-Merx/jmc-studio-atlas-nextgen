#include "AtlasSessionController.hpp"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <thread>

using namespace atlas;

static float channelRms(const dsp::AudioBuffer& buf, ChannelCount ch, BufferSize n) {
    if (ch >= buf.channels() || n == 0) return 0.0f;
    double sum = 0.0;
    const float* d = buf.channelData(ch);
    for (BufferSize i = 0; i < n; ++i) sum += static_cast<double>(d[i]) * static_cast<double>(d[i]);
    return static_cast<float>(std::sqrt(sum / static_cast<double>(n)));
}

int main() {
    // -------------------------------------------------------------------------
    // 1. HIGH-07: Multi-channel output routing (12-channel interface:
    //    Master -> Out 1-2, Independent Cue Bus + Metronome -> Out 3-4, Out 5-12 silent)
    // -------------------------------------------------------------------------
    {
        graph::AudioGraph g;
        g.setBpm(120.0);
        const size_t cueBus = g.addBus("Headphone Cue");
        g.bus(cueBus).routeToMaster = false;
        g.bus(cueBus).outputChannelOffset = 2; // Out 3-4 (0-indexed 2, 3)

        const size_t tMain = g.addTrack("Main Synth");
        graph::AudioClip mainClip;
        mainClip.channels = 2;
        mainClip.timelineStart = 0;
        mainClip.samples.assign(2, std::vector<float>(2048, 0.0f));
        for (size_t i = 0; i < 2048; ++i) {
            const float v = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
            mainClip.samples[0][i] = v;
            mainClip.samples[1][i] = v;
        }
        g.track(tMain).clips.push_back(std::move(mainClip));

        const size_t tCueSrc = g.addTrack("Cue Source");
        g.track(tCueSrc).gainLinear = 0.0f; // Do NOT feed Master directly
        g.track(tCueSrc).sends.push_back(graph::SendRoute{cueBus, 1.0f, true}); // Pre-fader send to Cue Bus
        graph::AudioClip cueClip;
        cueClip.channels = 2;
        cueClip.timelineStart = 0;
        cueClip.samples.assign(2, std::vector<float>(2048, 0.0f));
        for (size_t i = 0; i < 2048; ++i) {
            const float v = 0.6f * std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(i) / 48000.0f);
            cueClip.samples[0][i] = v;
            cueClip.samples[1][i] = v;
        }
        g.track(tCueSrc).clips.push_back(std::move(cueClip));

        g.setMasterOutputChannelOffset(0); // Out 1-2
        g.prepare(48000.0, 256);

        core::Metronome met;
        met.prepare(48000.0);
        met.setEnabled(true);
        met.setOutputChannelOffset(4); // Out 5-6 (0-indexed 4, 5)

        dsp::AudioBuffer out12(12, 256);
        out12.clear(256);
        g.processBlock(0, nullptr, out12, 256, nullptr, nullptr);
        met.processRT(0, out12, 256);

        const float rmsMaster = channelRms(out12, 0, 256);
        const float rmsCue    = channelRms(out12, 2, 256);
        const float rmsClick  = channelRms(out12, 4, 256);
        const float rmsUnused = channelRms(out12, 6, 256);
        if (rmsMaster < 0.2f || rmsCue < 0.2f || rmsClick < 0.05f || rmsUnused > 1e-6f) {
            std::cerr << "[FAIL] HIGH-07 multichannel output isolation failed: "
                      << "master=" << rmsMaster << " cue=" << rmsCue
                      << " click=" << rmsClick << " unused=" << rmsUnused << "\n";
            return 1;
        }

        // Verify offline 2-ch export still routes master safely to channels 0-1 even if masterOffset == 6
        g.setMasterOutputChannelOffset(6);
        dsp::AudioBuffer out2(2, 256);
        out2.clear(256);
        g.processBlock(0, nullptr, out2, 256, nullptr, nullptr);
        if (channelRms(out2, 0, 256) < 0.2f) {
            std::cerr << "[FAIL] HIGH-07 2-ch master fallback failed\n";
            return 1;
        }

        // Verify JSON v2 persistence of bus routeToMaster/outputChannelOffset + masterOutputChannelOffset + TempoMap
        core::TempoMap tm;
        tm.clear();
        tm.addChange(core::TimeSignatureChange{0, 120.0, 4, 4});
        tm.addChange(core::TimeSignatureChange{96000, 180.0, 3, 4});
        g.setTempoMap(tm);

        const auto projPath = (std::filesystem::temp_directory_path() / "atlas_test_routing_tm.atlasproj").string();
        project::ProjectMetadata meta;
        meta.projectName = "RoutingAndTempoMap";
        meta.bpm = 120.0;
        if (!project::saveProjectAtomic(projPath, meta, g)) {
            std::cerr << "[FAIL] saveProjectAtomic failed\n";
            return 1;
        }

        graph::AudioGraph loaded;
        project::ProjectMetadata loadedMeta;
        if (!project::loadProject(projPath, loadedMeta, loaded)) {
            std::cerr << "[FAIL] loadProject failed\n";
            return 1;
        }
        if (loaded.masterOutputChannelOffset() != 6 ||
            loaded.busCount() != 1 ||
            loaded.bus(0).routeToMaster.load() != false ||
            loaded.bus(0).outputChannelOffset.load() != 2 ||
            loaded.tempoMap().size() != 2 ||
            std::abs(loaded.tempoMap()[1].bpm - 180.0) > 0.01 ||
            loaded.tempoMap()[1].numerator != 3) {
            std::cerr << "[FAIL] JSON v2 persistence of routing/TempoMap mismatch\n";
            return 1;
        }
        std::filesystem::remove(projPath);
    }

    // -------------------------------------------------------------------------
    // 2. MED-04: TempoMap tickToSample + sampleToBarBeat + MidiClip dynamic tempo
    // -------------------------------------------------------------------------
    {
        core::TempoMap tm;
        tm.clear();
        tm.addChange(core::TimeSignatureChange{0, 120.0, 4, 4});     // Bar 1 = 4 beats @ 120 BPM = 2.0 s = 96,000 samples @ 48 kHz
        tm.addChange(core::TimeSignatureChange{96000, 180.0, 3, 4}); // Bar 2 = 3 beats @ 180 BPM = 1.0 s = 48,000 samples @ 48 kHz

        const SamplePos bar1Start = tm.tickToSample(4 * 480, 480, 48000.0);
        const SamplePos bar2Start = tm.tickToSample(7 * 480, 480, 48000.0);
        if (std::abs(bar1Start - 96000) > 2 || std::abs(bar2Start - 144000) > 2) {
            std::cerr << "[FAIL] MED-04 TempoMap::tickToSample mismatch: bar1="
                      << bar1Start << " bar2=" << bar2Start << "\n";
            return 1;
        }

        int bar = 0, beat = 0;
        tm.sampleToBarBeat(112000, 48000.0, bar, beat); // 96,000 + 16,000 samples = Bar 2, Beat 2
        const auto& e = tm.entryAt(112000);
        if (bar != 2 || beat != 2 || e.numerator != 3 || std::abs(e.bpm - 180.0) > 0.01) {
            std::cerr << "[FAIL] MED-04 TempoMap::sampleToBarBeat mismatch: bar=" << bar
                      << " beat=" << beat << " num=" << e.numerator << " bpm=" << e.bpm << "\n";
            return 1;
        }

        midi::MidiClip mc;
        mc.ppq = 480;
        mc.addNote(5 * 480, 240, 60, 100, 0); // Beat 1 of Bar 1 -> sample 112,000
        midi::MidiBuffer mb;
        mc.collectEventsForBlockRT(111900, 256, 48000.0, tm, mb);
        bool foundNoteOn = false;
        for (size_t i = 0; i < mb.size(); ++i) {
            if (mb[i].isNoteOn() && mb[i].data1 == 60 &&
                mb[i].sampleOffset == 100) {
                foundNoteOn = true;
            }
        }
        if (!foundNoteOn) {
            std::cerr << "[FAIL] MED-04 MidiClip::collectEventsForBlockRT did not trigger note at dynamic TempoMap offset\n";
            return 1;
        }
    }

    // -------------------------------------------------------------------------
    // 3. HIGH-06: Automatic device reset recovery (buffer size change 256 -> 512)
    //    + Physical/Virtual MIDI Input live audition & recording
    // -------------------------------------------------------------------------
    {
        ui::AtlasSessionController ctrl;
        if (!ctrl.openAudioEngine("loopback", "loopback-sim-0", 48000.0, 256, 8, 8)) {
            std::cerr << "[FAIL] openAudioEngine loopback failed\n";
            return 1;
        }

        // Trigger simulated ASIO/WASAPI reset request with new buffer size 512
        auto* sim = dynamic_cast<audio::LoopbackSimBackend*>(ctrl.audioBackend());
        if (!sim) {
            std::cerr << "[FAIL] expected LoopbackSimBackend\n";
            return 1;
        }
        sim->triggerSimulatedResetRequest(512);
        std::string status;
        if (!ctrl.pollDeviceHealthAndRecover(&status) || ctrl.metadata().bufferSize != 512) {
            std::cerr << "[FAIL] HIGH-06 pollDeviceHealthAndRecover failed: status=" << status
                      << " buf=" << ctrl.metadata().bufferSize << "\n";
            return 1;
        }

        // Open virtual MIDI input and record live MIDI notes into an armed MIDI track
        if (!ctrl.openMidiInput("virtual:loopback")) {
            std::cerr << "[FAIL] openMidiInput(virtual:loopback) failed\n";
            return 1;
        }
        const size_t midiTrack = ctrl.addMidiTrack("Live Synth");
        {
            auto guard = ctrl.graph().beginStructuralMutation();
            for (size_t i = 0; i < ctrl.graph().trackCount(); ++i) ctrl.graph().track(i).recordArmed = false;
            ctrl.graph().track(midiTrack).recordArmed = true;
        }

        if (!ctrl.startRecording(0)) {
            std::cerr << "[FAIL] startRecording MIDI track failed: " << ctrl.lastError() << "\n";
            return 1;
        }

        ctrl.midiInput().injectEvent(midi::MidiEvent::noteOn(0, 0, 64, 110));
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        ctrl.midiInput().injectEvent(midi::MidiEvent::noteOff(0, 0, 64));
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        ctrl.stopRecording();

        if (ctrl.graph().track(midiTrack).midiClips.empty() ||
            ctrl.graph().track(midiTrack).midiClips.back().notes.empty() ||
            ctrl.graph().track(midiTrack).midiClips.back().notes.front().pitch != 64) {
            std::cerr << "[FAIL] Live MIDI recording did not capture Note 64 into armed MIDI track\n";
            return 1;
        }
        ctrl.closeAudioEngine();
    }

    std::cout << "[PASS] test_multichannel_output_routing_and_midi_input (HIGH-07, HIGH-06, MED-04, Live MIDI)\n";
    return 0;
}
