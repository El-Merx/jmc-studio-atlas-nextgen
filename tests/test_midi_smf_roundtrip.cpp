#include "atlas/midi/midi_clip.hpp"
#include "atlas/midi/smf_io.hpp"

#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>

int main() {
    using namespace atlas::midi;

    // 1) Create multi-track SMF document with tempo & time signature changes
    SmfDocument doc;
    doc.format = 1;
    doc.ppq = 480;
    doc.tempoEvents.push_back(SmfTempoEvent{0, 120.0});
    doc.tempoEvents.push_back(SmfTempoEvent{1920, 140.0});
    doc.timeSignatureEvents.push_back(SmfTimeSignatureEvent{0, 4, 4});
    doc.timeSignatureEvents.push_back(SmfTimeSignatureEvent{1920, 3, 4});

    MidiClip piano;
    piano.name = "Grand Piano";
    piano.ppq = 480;
    const uint64_t n1 = piano.addNote(0, 480, 60, 100, 0);
    const uint64_t n2 = piano.addNote(480, 480, 64, 95, 0);
    const uint64_t n3 = piano.addNote(960, 960, 67, 110, 0);
    piano.ccEvents.push_back(MidiCCPoint{0, 0, 64, 127}); // Sustain ON
    piano.ccEvents.push_back(MidiCCPoint{1920, 0, 64, 0}); // Sustain OFF

    // Verify Piano Roll editing operations
    piano.moveNote(n2, 500, 65);
    piano.resizeNote(n2, 460);
    piano.setNoteVelocity(n1, 108);
    (void)n3;

    // Verify musical quantization to 1/16th grid (120 ticks @ 480 PPQ)
    piano.quantize(120, 1.0f, 0.0f);
    // 500 snapped to nearest 120 -> 480
    if (piano.notes[1].startTick != 480) {
        std::cerr << "FAIL: Quantize expected 480, got " << piano.notes[1].startTick << "\n";
        return 1;
    }

    MidiClip drums;
    drums.name = "Studio Drums";
    drums.ppq = 480;
    drums.addNote(0, 120, 36, 120, 9);    // Kick ch 10 (0-based 9)
    drums.addNote(480, 120, 38, 115, 9);  // Snare
    drums.addNote(960, 120, 42, 90, 9);   // Hi-Hat

    doc.tracks.push_back(piano);
    doc.tracks.push_back(drums);

    // 2) Export to .mid and re-import
    const std::string midPath = "test_atlas_stage2.mid";
    if (!writeStandardMidiFile(midPath, doc)) {
        std::cerr << "FAIL: writeStandardMidiFile failed.\n";
        return 1;
    }

    SmfDocument loaded;
    const bool okRead = readStandardMidiFile(midPath, loaded);
    std::remove(midPath.c_str());

    if (!okRead) {
        std::cerr << "FAIL: readStandardMidiFile failed.\n";
        return 1;
    }

    if (loaded.ppq != 480 || loaded.tracks.size() != 2) {
        std::cerr << "FAIL: Expected ppq=480 and 2 tracks, got ppq=" << loaded.ppq
                  << " tracks=" << loaded.tracks.size() << "\n";
        return 1;
    }
    if (loaded.tempoEvents.size() != 2 || std::fabs(loaded.tempoEvents[1].bpm - 140.0) > 0.1) {
        std::cerr << "FAIL: Tempo events round-trip mismatch.\n";
        return 1;
    }
    if (loaded.timeSignatureEvents.size() != 2 || loaded.timeSignatureEvents[1].numerator != 3) {
        std::cerr << "FAIL: Time signature events round-trip mismatch.\n";
        return 1;
    }
    if (loaded.tracks[0].notes.size() != 3 || loaded.tracks[1].notes.size() != 3) {
        std::cerr << "FAIL: Note count mismatch after SMF round-trip.\n";
        return 1;
    }
    if (loaded.tracks[0].ccEvents.size() != 2) {
        std::cerr << "FAIL: CC events count mismatch after SMF round-trip.\n";
        return 1;
    }
    if (loaded.tracks[1].notes[0].channel != 9 || loaded.tracks[1].notes[0].pitch != 36) {
        std::cerr << "FAIL: Drum channel/pitch mismatch after SMF round-trip.\n";
        return 1;
    }

    std::cout << "PASS: SMF Type 1 export/import (2 tracks, tempo/meter changes, CC, notes) + Piano Roll quantization verified.\n";
    return 0;
}
