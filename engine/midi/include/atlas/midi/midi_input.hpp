#pragma once

#include "atlas/core/spsc_ring_buffer.hpp"
#include "atlas/midi/midi_event.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace atlas::midi {

struct MidiInputDeviceInfo {
    std::string id;   // "winmm:<index>" or "virtual:loopback"
    std::string name;
    bool isVirtual{false};
};

/// Real-time lock-free physical MIDI input backend (Windows WinMM midiInOpen + cross-platform
/// virtual loopback device for automated CI tests). Incoming short MIDI messages (NoteOn/Off,
/// CC, PitchBend) are pushed into a 1024-event SPSC ring buffer and drained wait-free in the RT callback.
class MidiInputDevice {
public:
    MidiInputDevice();
    ~MidiInputDevice();

    MidiInputDevice(const MidiInputDevice&) = delete;
    MidiInputDevice& operator=(const MidiInputDevice&) = delete;

    [[nodiscard]] static std::vector<MidiInputDeviceInfo> enumerateDevices();

    bool open(const std::string& deviceId);
    void close();

    [[nodiscard]] bool isOpen() const noexcept;
    [[nodiscard]] const std::string& activeDeviceId() const noexcept;
    [[nodiscard]] const std::string& activeDeviceName() const noexcept;

    /// Injects a live MIDI event (used by virtual keyboard / automated CI tests). Thread-safe, lock-free.
    bool injectEvent(const MidiEvent& ev) noexcept;

    /// RT-SAFE: drains all pending incoming MIDI events into `outBuffer`. Zero heap allocations.
    size_t drainToBufferRT(MidiBuffer& outBuffer) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace atlas::midi
