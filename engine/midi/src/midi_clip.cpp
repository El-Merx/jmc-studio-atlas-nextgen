#include "atlas/midi/midi_clip.hpp"

#include <algorithm>
#include <cmath>

namespace atlas::midi {

uint64_t MidiClip::addNote(int64_t startTick,
                           int64_t durationTicks,
                           uint8_t pitch,
                           uint8_t velocity,
                           uint8_t channel) {
    MidiNote n;
    n.id = nextNoteId_++;
    n.startTick = std::max<int64_t>(0, startTick);
    n.durationTicks = std::max<int64_t>(1, durationTicks);
    n.pitch = static_cast<uint8_t>(pitch & 0x7Fu);
    n.velocity = static_cast<uint8_t>(std::clamp<int>(velocity, 1, 127));
    n.channel = static_cast<uint8_t>(channel & 0x0Fu);
    notes.push_back(n);
    return n.id;
}

bool MidiClip::removeNote(uint64_t noteId) {
    const auto it = std::remove_if(notes.begin(), notes.end(),
                                   [noteId](const MidiNote& n) { return n.id == noteId; });
    if (it == notes.end()) {
        return false;
    }
    notes.erase(it, notes.end());
    return true;
}

bool MidiClip::moveNote(uint64_t noteId, int64_t newStartTick, uint8_t newPitch) {
    for (auto& n : notes) {
        if (n.id == noteId) {
            n.startTick = std::max<int64_t>(0, newStartTick);
            n.pitch = static_cast<uint8_t>(newPitch & 0x7Fu);
            return true;
        }
    }
    return false;
}

bool MidiClip::resizeNote(uint64_t noteId, int64_t newDurationTicks) {
    for (auto& n : notes) {
        if (n.id == noteId) {
            n.durationTicks = std::max<int64_t>(1, newDurationTicks);
            return true;
        }
    }
    return false;
}

bool MidiClip::setNoteVelocity(uint64_t noteId, uint8_t newVelocity) {
    for (auto& n : notes) {
        if (n.id == noteId) {
            n.velocity = static_cast<uint8_t>(std::clamp<int>(newVelocity, 1, 127));
            return true;
        }
    }
    return false;
}

void MidiClip::quantize(int64_t gridTicks, float strength, float swing) {
    if (gridTicks <= 0) {
        return;
    }
    const double str = std::clamp(static_cast<double>(strength), 0.0, 1.0);
    const double sw = std::clamp(static_cast<double>(swing), 0.0, 1.0);

    for (auto& n : notes) {
        const int64_t gridIndex = static_cast<int64_t>(std::llround(static_cast<double>(n.startTick) / static_cast<double>(gridTicks)));
        double targetTick = static_cast<double>(gridIndex * gridTicks);
        // Apply swing delay to odd off-beat subdivisions
        if ((gridIndex & 1) != 0 && sw > 0.0) {
            targetTick += static_cast<double>(gridTicks) * (sw * 0.5);
        }
        const double blended = static_cast<double>(n.startTick) + (targetTick - static_cast<double>(n.startTick)) * str;
        n.startTick = std::max<int64_t>(0, static_cast<int64_t>(std::llround(blended)));
    }
}

void MidiClip::collectEventsForBlockRT(SamplePos timelinePos,
                                       BufferSize numFrames,
                                       SampleRate sampleRate,
                                       double bpm,
                                       MidiBuffer& outBuffer) const noexcept {
    if (sampleRate <= 0.0 || bpm <= 0.0 || ppq == 0 || numFrames == 0) {
        return;
    }

    const SamplePos blockStart = timelinePos;
    const SamplePos blockEnd = timelinePos + static_cast<SamplePos>(numFrames);
    const double samplesPerTick = (60.0 / bpm) * sampleRate / static_cast<double>(ppq);

    for (const auto& n : notes) {
        const SamplePos noteOnSample = timelineStartSample +
                                       static_cast<SamplePos>(std::llround(static_cast<double>(n.startTick) * samplesPerTick));
        const SamplePos noteOffSample = timelineStartSample +
                                        static_cast<SamplePos>(std::llround(static_cast<double>(n.startTick + n.durationTicks) * samplesPerTick));

        if (noteOnSample >= blockStart && noteOnSample < blockEnd) {
            const BufferSize offset = static_cast<BufferSize>(noteOnSample - blockStart);
            outBuffer.addEvent(MidiEvent::noteOn(offset, n.channel, n.pitch, n.velocity));
        }
        if (noteOffSample >= blockStart && noteOffSample < blockEnd) {
            const BufferSize offset = static_cast<BufferSize>(noteOffSample - blockStart);
            outBuffer.addEvent(MidiEvent::noteOff(offset, n.channel, n.pitch, 0));
        }
    }

    for (const auto& cc : ccEvents) {
        const SamplePos ccSample = timelineStartSample +
                                   static_cast<SamplePos>(std::llround(static_cast<double>(cc.tick) * samplesPerTick));
        if (ccSample >= blockStart && ccSample < blockEnd) {
            const BufferSize offset = static_cast<BufferSize>(ccSample - blockStart);
            outBuffer.addEvent(MidiEvent::controlChange(offset, cc.channel, cc.controller, cc.value));
        }
    }
}

void MidiClip::collectEventsForBlockRT(SamplePos timelinePos,
                                       BufferSize numFrames,
                                       SampleRate sampleRate,
                                       const core::TempoMap& tempoMap,
                                       MidiBuffer& outBuffer) const noexcept {
    if (sampleRate <= 0.0 || ppq == 0 || numFrames == 0) {
        return;
    }
    if (tempoMap.size() <= 1) {
        collectEventsForBlockRT(timelinePos, numFrames, sampleRate, tempoMap.entryAt(timelinePos).bpm, outBuffer);
        return;
    }

    const SamplePos blockStart = timelinePos;
    const SamplePos blockEnd = timelinePos + static_cast<SamplePos>(numFrames);

    for (const auto& n : notes) {
        const SamplePos noteOnSample = timelineStartSample + tempoMap.tickToSample(n.startTick, ppq, sampleRate);
        const SamplePos noteOffSample = timelineStartSample + tempoMap.tickToSample(n.startTick + n.durationTicks, ppq, sampleRate);

        if (noteOnSample >= blockStart && noteOnSample < blockEnd) {
            const BufferSize offset = static_cast<BufferSize>(noteOnSample - blockStart);
            outBuffer.addEvent(MidiEvent::noteOn(offset, n.channel, n.pitch, n.velocity));
        }
        if (noteOffSample >= blockStart && noteOffSample < blockEnd) {
            const BufferSize offset = static_cast<BufferSize>(noteOffSample - blockStart);
            outBuffer.addEvent(MidiEvent::noteOff(offset, n.channel, n.pitch, 0));
        }
    }

    for (const auto& cc : ccEvents) {
        const SamplePos ccSample = timelineStartSample + tempoMap.tickToSample(cc.tick, ppq, sampleRate);
        if (ccSample >= blockStart && ccSample < blockEnd) {
            const BufferSize offset = static_cast<BufferSize>(ccSample - blockStart);
            outBuffer.addEvent(MidiEvent::controlChange(offset, cc.channel, cc.controller, cc.value));
        }
    }
}

} // namespace atlas::midi
