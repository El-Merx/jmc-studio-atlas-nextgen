#pragma once

#include "atlas/core/types.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

namespace atlas::midi {

/// Compact, trivially-copyable sample-accurate MIDI event (RT-safe).
struct MidiEvent {
    BufferSize sampleOffset{0};
    uint8_t status{0};
    uint8_t data1{0};
    uint8_t data2{0};

    [[nodiscard]] uint8_t type() const noexcept { return status & 0xF0u; }
    [[nodiscard]] uint8_t channel() const noexcept { return status & 0x0Fu; }
    [[nodiscard]] uint8_t pitch() const noexcept { return data1; }
    [[nodiscard]] uint8_t velocity() const noexcept { return data2; }

    [[nodiscard]] bool isNoteOn() const noexcept { return type() == 0x90u && data2 > 0; }
    [[nodiscard]] bool isNoteOff() const noexcept {
        return type() == 0x80u || (type() == 0x90u && data2 == 0);
    }
    [[nodiscard]] bool isControlChange() const noexcept { return type() == 0xB0u; }
    [[nodiscard]] bool isPitchBend() const noexcept { return type() == 0xE0u; }

    static constexpr MidiEvent noteOn(BufferSize offset, uint8_t ch, uint8_t pitch, uint8_t velocity) noexcept {
        return MidiEvent{offset, static_cast<uint8_t>(0x90u | (ch & 0x0Fu)),
                         static_cast<uint8_t>(pitch & 0x7Fu), static_cast<uint8_t>(velocity & 0x7Fu)};
    }

    static constexpr MidiEvent noteOff(BufferSize offset, uint8_t ch, uint8_t pitch, uint8_t velocity = 0) noexcept {
        return MidiEvent{offset, static_cast<uint8_t>(0x80u | (ch & 0x0Fu)),
                         static_cast<uint8_t>(pitch & 0x7Fu), static_cast<uint8_t>(velocity & 0x7Fu)};
    }

    static constexpr MidiEvent controlChange(BufferSize offset, uint8_t ch, uint8_t cc, uint8_t value) noexcept {
        return MidiEvent{offset, static_cast<uint8_t>(0xB0u | (ch & 0x0Fu)),
                         static_cast<uint8_t>(cc & 0x7Fu), static_cast<uint8_t>(value & 0x7Fu)};
    }

    static constexpr MidiEvent pitchBend(BufferSize offset, uint8_t ch, uint16_t value14bit) noexcept {
        return MidiEvent{offset, static_cast<uint8_t>(0xE0u | (ch & 0x0Fu)),
                         static_cast<uint8_t>(value14bit & 0x7Fu),
                         static_cast<uint8_t>((value14bit >> 7) & 0x7Fu)};
    }
};

/// Fixed-capacity RT-safe MIDI event buffer (zero heap allocations in RT).
class MidiBuffer {
public:
    static constexpr size_t kMaxEvents = 1024;

    void clear() noexcept { count_ = 0; }

    bool addEvent(const MidiEvent& ev) noexcept {
        if (count_ >= kMaxEvents) {
            return false;
        }
        events_[count_++] = ev;
        return true;
    }

    void sortBySampleOffset() noexcept {
        std::sort(events_.begin(), events_.begin() + static_cast<std::ptrdiff_t>(count_),
                  [](const MidiEvent& a, const MidiEvent& b) {
                      return a.sampleOffset < b.sampleOffset;
                  });
    }

    [[nodiscard]] size_t size() const noexcept { return count_; }
    [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
    [[nodiscard]] const MidiEvent& operator[](size_t i) const noexcept { return events_[i]; }
    [[nodiscard]] const MidiEvent* data() const noexcept { return events_.data(); }

private:
    std::array<MidiEvent, kMaxEvents> events_{};
    size_t count_{0};
};

} // namespace atlas::midi
