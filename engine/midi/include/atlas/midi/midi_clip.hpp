#pragma once

#include "atlas/core/metronome.hpp"
#include "atlas/core/types.hpp"
#include "atlas/midi/midi_event.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace atlas::midi {

struct MidiNote {
    uint64_t id{0};
    int64_t startTick{0};
    int64_t durationTicks{480};
    uint8_t pitch{60};
    uint8_t velocity{100};
    uint8_t channel{0};
};

struct MidiCCPoint {
    int64_t tick{0};
    uint8_t channel{0};
    uint8_t controller{1};
    uint8_t value{0};
};

/// Non-destructive MIDI clip with Piano Roll editing & musical quantization.
class MidiClip {
public:
    std::string name{"MIDI Clip"};
    SamplePos timelineStartSample{0};
    uint16_t ppq{480}; // Ticks per quarter note
    std::vector<MidiNote> notes;
    std::vector<MidiCCPoint> ccEvents;

    uint64_t addNote(int64_t startTick, int64_t durationTicks, uint8_t pitch, uint8_t velocity, uint8_t channel = 0);
    bool removeNote(uint64_t noteId);
    bool moveNote(uint64_t noteId, int64_t newStartTick, uint8_t newPitch);
    bool resizeNote(uint64_t noteId, int64_t newDurationTicks);
    bool setNoteVelocity(uint64_t noteId, uint8_t newVelocity);

    /// Musical quantization: snaps note start ticks to `gridTicks` with `strength` (0..1) and `swing` (0..1).
    void quantize(int64_t gridTicks, float strength = 1.0f, float swing = 0.0f);

    /// RT-SAFE: collects sample-accurate NoteOn, NoteOff, and CC events falling within
    /// [timelinePos, timelinePos + numFrames) using constant `bpm`. Zero heap allocations.
    void collectEventsForBlockRT(SamplePos timelinePos,
                                 BufferSize numFrames,
                                 SampleRate sampleRate,
                                 double bpm,
                                 MidiBuffer& outBuffer) const noexcept;

    /// RT-SAFE: collects sample-accurate events respecting all tempo changes in `tempoMap` (MED-04).
    void collectEventsForBlockRT(SamplePos timelinePos,
                                 BufferSize numFrames,
                                 SampleRate sampleRate,
                                 const core::TempoMap& tempoMap,
                                 MidiBuffer& outBuffer) const noexcept;

private:
    uint64_t nextNoteId_{1};
};

} // namespace atlas::midi
