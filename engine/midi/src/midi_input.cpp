#include "atlas/midi/midi_input.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

#include <cstdio>

namespace atlas::midi {

#ifdef _WIN32
namespace {
std::string wideToUtf8(const wchar_t* wstr) {
    if (!wstr) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}
} // namespace
#endif

struct MidiInputDevice::Impl {
    core::SpscRingBuffer<MidiEvent> ring{1024};
    std::atomic<bool> opened{false};
    std::string devId;
    std::string devName;
#ifdef _WIN32
    HMIDIIN handle{nullptr};

    static void CALLBACK midiInProc(HMIDIIN, UINT wMsg, DWORD_PTR dwInstance, DWORD_PTR dwParam1, DWORD_PTR) {
        if (wMsg != MIM_DATA || dwInstance == 0) return;
        auto* self = reinterpret_cast<Impl*>(dwInstance);
        const uint8_t status = static_cast<uint8_t>(dwParam1 & 0xFFu);
        const uint8_t d1 = static_cast<uint8_t>((dwParam1 >> 8) & 0x7Fu);
        const uint8_t d2 = static_cast<uint8_t>((dwParam1 >> 16) & 0x7Fu);
        const uint8_t type = status & 0xF0u;
        if (type == 0x80u || type == 0x90u || type == 0xB0u || type == 0xE0u) {
            MidiEvent ev;
            ev.sampleOffset = 0;
            ev.status = status;
            ev.data1 = d1;
            ev.data2 = d2;
            (void)self->ring.push(ev);
        }
    }
#endif
};

MidiInputDevice::MidiInputDevice() : impl_(std::make_unique<Impl>()) {}
MidiInputDevice::~MidiInputDevice() { close(); }

std::vector<MidiInputDeviceInfo> MidiInputDevice::enumerateDevices() {
    std::vector<MidiInputDeviceInfo> devs;
#ifdef _WIN32
    const UINT n = midiInGetNumDevs();
    for (UINT i = 0; i < n; ++i) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            MidiInputDeviceInfo info;
            info.id = "winmm:" + std::to_string(i);
            info.name = wideToUtf8(caps.szPname);
            info.isVirtual = false;
            devs.push_back(std::move(info));
        }
    }
#endif
    devs.push_back(MidiInputDeviceInfo{"virtual:loopback", "ATLAS Virtual MIDI Keyboard / Loopback", true});
    return devs;
}

bool MidiInputDevice::open(const std::string& deviceId) {
    close();
    impl_->ring.reset();
    if (deviceId.empty() || deviceId == "virtual:loopback") {
        impl_->devId = "virtual:loopback";
        impl_->devName = "ATLAS Virtual MIDI Keyboard / Loopback";
        impl_->opened.store(true, std::memory_order_release);
        return true;
    }

#ifdef _WIN32
    if (deviceId.rfind("winmm:", 0) == 0) {
        unsigned idx = 0;
        if (std::sscanf(deviceId.c_str() + 6, "%u", &idx) != 1) return false;
        if (idx >= midiInGetNumDevs()) return false;
        MIDIINCAPSW caps{};
        midiInGetDevCapsW(idx, &caps, sizeof(caps));
        const MMRESULT mr = midiInOpen(&impl_->handle, idx,
                                       reinterpret_cast<DWORD_PTR>(&Impl::midiInProc),
                                       reinterpret_cast<DWORD_PTR>(impl_.get()),
                                       CALLBACK_FUNCTION);
        if (mr != MMSYSERR_NOERROR || !impl_->handle) {
            impl_->handle = nullptr;
            return false;
        }
        if (midiInStart(impl_->handle) != MMSYSERR_NOERROR) {
            midiInClose(impl_->handle);
            impl_->handle = nullptr;
            return false;
        }
        impl_->devId = deviceId;
        impl_->devName = wideToUtf8(caps.szPname);
        impl_->opened.store(true, std::memory_order_release);
        return true;
    }
#endif
    return false;
}

void MidiInputDevice::close() {
    impl_->opened.store(false, std::memory_order_release);
#ifdef _WIN32
    if (impl_->handle) {
        midiInStop(impl_->handle);
        midiInReset(impl_->handle);
        midiInClose(impl_->handle);
        impl_->handle = nullptr;
    }
#endif
    impl_->devId.clear();
    impl_->devName.clear();
}

bool MidiInputDevice::isOpen() const noexcept { return impl_->opened.load(std::memory_order_acquire); }
const std::string& MidiInputDevice::activeDeviceId() const noexcept { return impl_->devId; }
const std::string& MidiInputDevice::activeDeviceName() const noexcept { return impl_->devName; }

bool MidiInputDevice::injectEvent(const MidiEvent& ev) noexcept {
    if (!impl_->opened.load(std::memory_order_acquire)) return false;
    return impl_->ring.push(ev);
}

size_t MidiInputDevice::drainToBufferRT(MidiBuffer& outBuffer) noexcept {
    if (!impl_->opened.load(std::memory_order_acquire)) return 0;
    size_t count = 0;
    MidiEvent ev{};
    while (impl_->ring.pop(ev)) {
        if (!outBuffer.addEvent(ev)) break;
        ++count;
    }
    return count;
}

} // namespace atlas::midi
