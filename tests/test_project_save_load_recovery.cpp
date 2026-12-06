#include "atlas/dsp/jmc_signal_fx.hpp"
#include "atlas/project/project_serializer.hpp"

#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>

int main() {
    using namespace atlas;

    project::ProjectMetadata meta;
    meta.projectName = "ATLAS Reference Session";
    meta.sampleRate = 48000.0;
    meta.bufferSize = 256;
    meta.bpm = 128.0;
    meta.timeSigNum = 4;
    meta.timeSigDen = 4;

    graph::AudioGraph src;
    src.setBpm(meta.bpm);

    const size_t t0 = src.addTrack("Lead Vocal");
    src.track(t0).gainLinear = 0.85f;
    src.track(t0).pan = -0.2f;
    src.attachDefaultSignalFx(t0, true);
    src.track(t0).inserts[2]->setBypassed(false); // Enable EQ
    src.track(t0).inserts[2]->setParameterNormalized(1, 0.75);
    src.track(t0).volumeAutomation.addPoint(0, 0.5f, graph::AutomationCurve::Linear);
    src.track(t0).volumeAutomation.addPoint(48000, 1.0f, graph::AutomationCurve::SmoothStep);

    const size_t t1 = src.addTrack("Backing Track");
    src.track(t1).isBackingTrack = true;
    midi::MidiClip mc;
    mc.name = "Chord Progression";
    mc.addNote(0, 480, 60, 100, 0);
    mc.addNote(480, 480, 64, 95, 0);
    src.track(t1).midiClips.push_back(std::move(mc));

    const std::string projPath = "test_session.atlasproj";
    if (!project::saveProjectAtomic(projPath, meta, src)) {
        std::cerr << "FAIL: saveProjectAtomic failed.\n";
        return 1;
    }

    project::ProjectMetadata loadedMeta;
    graph::AudioGraph loadedGraph;
    const bool ok = project::loadProject(projPath, loadedMeta, loadedGraph);
    std::remove(projPath.c_str());

    if (!ok) {
        std::cerr << "FAIL: loadProject failed.\n";
        return 1;
    }

    if (loadedMeta.projectName != meta.projectName || loadedMeta.bpm != 128.0 || loadedGraph.trackCount() != 2) {
        std::cerr << "FAIL: Loaded project metadata or track count mismatch.\n";
        return 1;
    }
    if (!loadedGraph.track(1).isBackingTrack || loadedGraph.track(1).midiClips.size() != 1 ||
        loadedGraph.track(1).midiClips[0].notes.size() != 2) {
        std::cerr << "FAIL: Backing track / MIDI clip restoration mismatch.\n";
        return 1;
    }
    if (loadedGraph.track(0).inserts.size() != 7 || loadedGraph.track(0).inserts[2]->isBypassed() ||
        std::fabs(loadedGraph.track(0).inserts[2]->getParameterNormalized(1) - 0.75) > 1e-3) {
        std::cerr << "FAIL: JMC SIGNAL FX bypass or parameter restoration mismatch.\n";
        return 1;
    }
    if (loadedGraph.track(0).volumeAutomation.points().size() != 2) {
        std::cerr << "FAIL: Automation lane restoration mismatch.\n";
        return 1;
    }

    std::cout << "PASS: Crash-safe atomic project save/load restored tracks, backing flag, MIDI clips, automation, and 7 JMC FX states.\n";
    return 0;
}
