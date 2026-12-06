#pragma once

#include "atlas/midi/midi_clip.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace atlas::midi {

struct SmfTempoEvent {
    int64_t tick{0};
    double bpm{120.0};
};

struct SmfTimeSignatureEvent {
    int64_t tick{0};
    uint8_t numerator{4};
    uint8_t denominator{4};
};

struct SmfDocument {
    uint16_t format{1}; // SMF Type 1 (multitrack)
    uint16_t ppq{480};
    std::vector<MidiClip> tracks;
    std::vector<SmfTempoEvent> tempoEvents;
    std::vector<SmfTimeSignatureEvent> timeSignatureEvents;
};

/// Standard MIDI File (SMF Type 0 & Type 1) importer and exporter.
bool readStandardMidiFile(const std::string& path, SmfDocument& outDoc);
bool writeStandardMidiFile(const std::string& path, const SmfDocument& doc);

} // namespace atlas::midi
