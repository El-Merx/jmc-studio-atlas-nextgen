#include "atlas/vst3/vst3_host.hpp"

#include "atlas/core/spsc_ring_buffer.hpp"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstattributes.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivsthostapplication.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/vstspeaker.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <unordered_map>

namespace fs = std::filesystem;

namespace atlas::vst3 {

namespace {

std::string tuidToHex(const Steinberg::TUID& uid) {
    char buf[33]{};
    for (int i = 0; i < 16; ++i) {
        std::snprintf(buf + i * 2, 3, "%02X", static_cast<unsigned char>(uid[i]));
    }
    return std::string(buf, 32);
}

std::string utf16ToUtf8Basic(const Steinberg::Vst::TChar* src) {
    std::string out;
    if (!src) return out;
    for (size_t i = 0; src[i] != 0 && i < 256; ++i) {
        const uint32_t ch = static_cast<uint16_t>(src[i]);
        if (ch < 0x80u) {
            out.push_back(static_cast<char>(ch));
        } else if (ch < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (ch >> 6)));
            out.push_back(static_cast<char>(0x80u | (ch & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xE0u | (ch >> 12)));
            out.push_back(static_cast<char>(0x80u | ((ch >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (ch & 0x3Fu)));
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Compliant IAttributeList & IMessage for dual-component VST3 plugins (Ozone, etc.)
// ---------------------------------------------------------------------------
class AtlasAttributeList final : public Steinberg::Vst::IAttributeList {
public:
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IAttributeList::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IAttributeList*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refCount_; }
    Steinberg::uint32 PLUGIN_API release() override {
        const auto r = --refCount_;
        if (r == 0) delete this;
        return r;
    }

    Steinberg::tresult PLUGIN_API setInt(AttrID id, Steinberg::int64 value) override {
        if (!id) return Steinberg::kInvalidArgument;
        ints_[id] = value;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getInt(AttrID id, Steinberg::int64& value) override {
        if (!id) return Steinberg::kInvalidArgument;
        const auto it = ints_.find(id);
        if (it == ints_.end()) return Steinberg::kResultFalse;
        value = it->second;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setFloat(AttrID id, double value) override {
        if (!id) return Steinberg::kInvalidArgument;
        floats_[id] = value;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getFloat(AttrID id, double& value) override {
        if (!id) return Steinberg::kInvalidArgument;
        const auto it = floats_.find(id);
        if (it == floats_.end()) return Steinberg::kResultFalse;
        value = it->second;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setString(AttrID id, const Steinberg::Vst::TChar* string) override {
        if (!id || !string) return Steinberg::kInvalidArgument;
        std::vector<Steinberg::Vst::TChar> v;
        for (size_t i = 0; i < 4096; ++i) {
            v.push_back(string[i]);
            if (string[i] == 0) break;
        }
        if (v.empty() || v.back() != 0) v.push_back(0);
        strings_[id] = std::move(v);
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getString(AttrID id, Steinberg::Vst::TChar* string,
                                            Steinberg::uint32 sizeInBytes) override {
        if (!id || !string || sizeInBytes < sizeof(Steinberg::Vst::TChar)) return Steinberg::kInvalidArgument;
        const auto it = strings_.find(id);
        if (it == strings_.end()) return Steinberg::kResultFalse;
        const size_t maxChars = sizeInBytes / sizeof(Steinberg::Vst::TChar);
        const size_t copyCount = std::min(maxChars - 1, it->second.size() > 0 ? it->second.size() - 1 : 0);
        if (copyCount > 0) {
            std::memcpy(string, it->second.data(), copyCount * sizeof(Steinberg::Vst::TChar));
        }
        string[copyCount] = 0;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setBinary(AttrID id, const void* data, Steinberg::uint32 sizeInBytes) override {
        if (!id || (!data && sizeInBytes > 0)) return Steinberg::kInvalidArgument;
        const auto* b = static_cast<const uint8_t*>(data);
        binaries_[id].assign(b, b + sizeInBytes);
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getBinary(AttrID id, const void*& data, Steinberg::uint32& sizeInBytes) override {
        if (!id) return Steinberg::kInvalidArgument;
        const auto it = binaries_.find(id);
        if (it == binaries_.end()) return Steinberg::kResultFalse;
        data = it->second.empty() ? nullptr : it->second.data();
        sizeInBytes = static_cast<Steinberg::uint32>(it->second.size());
        return Steinberg::kResultOk;
    }

private:
    std::atomic<Steinberg::uint32> refCount_{1};
    std::unordered_map<std::string, Steinberg::int64> ints_;
    std::unordered_map<std::string, double> floats_;
    std::unordered_map<std::string, std::vector<Steinberg::Vst::TChar>> strings_;
    std::unordered_map<std::string, std::vector<uint8_t>> binaries_;
};

class AtlasMessage final : public Steinberg::Vst::IMessage {
public:
    AtlasMessage() : attrs_(new AtlasAttributeList()) {}
    ~AtlasMessage() {
        if (attrs_) attrs_->release();
    }

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IMessage::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IMessage*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refCount_; }
    Steinberg::uint32 PLUGIN_API release() override {
        const auto r = --refCount_;
        if (r == 0) delete this;
        return r;
    }

    Steinberg::FIDString PLUGIN_API getMessageID() override { return msgId_.c_str(); }
    void PLUGIN_API setMessageID(Steinberg::FIDString id) override { msgId_ = id ? id : ""; }
    Steinberg::Vst::IAttributeList* PLUGIN_API getAttributes() override { return attrs_; }

private:
    std::atomic<Steinberg::uint32> refCount_{1};
    std::string msgId_;
    AtlasAttributeList* attrs_{nullptr};
};

// ---------------------------------------------------------------------------
// Compliant IHostApplication (with createInstance for IMessage & IAttributeList)
// ---------------------------------------------------------------------------
class AtlasHostApplication final : public Steinberg::Vst::IHostApplication {
public:
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IHostApplication::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IHostApplication*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refCount_; }
    Steinberg::uint32 PLUGIN_API release() override {
        const auto r = --refCount_;
        if (r == 0) delete this;
        return r;
    }
    Steinberg::tresult PLUGIN_API getName(Steinberg::Vst::String128 name) override {
        const char* hostName = "JMC Studio ATLAS";
        size_t i = 0;
        for (; hostName[i] != '\0' && i < 127; ++i) {
            name[i] = static_cast<Steinberg::Vst::TChar>(hostName[i]);
        }
        name[i] = 0;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API createInstance(Steinberg::TUID cid, Steinberg::TUID _iid, void** obj) override {
        if (!obj) return Steinberg::kInvalidArgument;
        if (Steinberg::FUnknownPrivate::iidEqual(cid, Steinberg::Vst::IMessage::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IMessage::iid)) {
            auto* m = new AtlasMessage();
            const auto r = m->queryInterface(_iid, obj);
            m->release();
            return r;
        }
        if (Steinberg::FUnknownPrivate::iidEqual(cid, Steinberg::Vst::IAttributeList::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IAttributeList::iid)) {
            auto* a = new AtlasAttributeList();
            const auto r = a->queryInterface(_iid, obj);
            a->release();
            return r;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }

private:
    std::atomic<Steinberg::uint32> refCount_{1};
};

// ---------------------------------------------------------------------------
// Memory-backed IBStream for component/controller state persistence
// ---------------------------------------------------------------------------
class MemoryBStream final : public Steinberg::IBStream {
public:
    MemoryBStream() = default;
    explicit MemoryBStream(std::vector<uint8_t> initial) : data_(std::move(initial)) {}

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::IBStream::iid)) {
            addRef();
            *obj = static_cast<Steinberg::IBStream*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refCount_; }
    Steinberg::uint32 PLUGIN_API release() override {
        const auto r = --refCount_;
        if (r == 0) delete this;
        return r;
    }

    Steinberg::tresult PLUGIN_API read(void* buffer, Steinberg::int32 numBytes, Steinberg::int32* numBytesRead) override {
        if (!buffer || numBytes < 0) return Steinberg::kInvalidArgument;
        const size_t avail = pos_ < data_.size() ? (data_.size() - pos_) : 0;
        const size_t toRead = std::min<size_t>(static_cast<size_t>(numBytes), avail);
        if (toRead > 0) {
            std::memcpy(buffer, data_.data() + pos_, toRead);
            pos_ += toRead;
        }
        if (numBytesRead) *numBytesRead = static_cast<Steinberg::int32>(toRead);
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API write(void* buffer, Steinberg::int32 numBytes, Steinberg::int32* numBytesWritten) override {
        if (!buffer || numBytes < 0) return Steinberg::kInvalidArgument;
        const size_t endPos = pos_ + static_cast<size_t>(numBytes);
        if (endPos > data_.size()) data_.resize(endPos);
        if (numBytes > 0) {
            std::memcpy(data_.data() + pos_, buffer, static_cast<size_t>(numBytes));
            pos_ = endPos;
        }
        if (numBytesWritten) *numBytesWritten = numBytes;
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API seek(Steinberg::int64 pos, Steinberg::int32 mode, Steinberg::int64* result) override {
        int64_t next = static_cast<int64_t>(pos_);
        if (mode == kIBSeekSet) next = pos;
        else if (mode == kIBSeekCur) next += pos;
        else if (mode == kIBSeekEnd) next = static_cast<int64_t>(data_.size()) + pos;
        if (next < 0) next = 0;
        pos_ = static_cast<size_t>(next);
        if (result) *result = next;
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API tell(Steinberg::int64* pos) override {
        if (!pos) return Steinberg::kInvalidArgument;
        *pos = static_cast<Steinberg::int64>(pos_);
        return Steinberg::kResultOk;
    }

    [[nodiscard]] const std::vector<uint8_t>& bytes() const noexcept { return data_; }

private:
    std::vector<uint8_t> data_;
    size_t pos_{0};
    std::atomic<Steinberg::uint32> refCount_{1};
};

// ---------------------------------------------------------------------------
// Preallocated RT-safe IEventList (zero allocations in audio callback)
// ---------------------------------------------------------------------------
class RtEventList final : public Steinberg::Vst::IEventList {
public:
    static constexpr size_t kMaxEvents = 1024;

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IEventList::iid)) {
            *obj = static_cast<Steinberg::Vst::IEventList*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    void clear() noexcept { count_ = 0; }

    Steinberg::int32 PLUGIN_API getEventCount() override {
        return static_cast<Steinberg::int32>(count_);
    }

    Steinberg::tresult PLUGIN_API getEvent(Steinberg::int32 index, Steinberg::Vst::Event& e) override {
        if (index < 0 || static_cast<size_t>(index) >= count_) return Steinberg::kInvalidArgument;
        e = events_[static_cast<size_t>(index)];
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API addEvent(Steinberg::Vst::Event& e) override {
        if (count_ >= kMaxEvents) return Steinberg::kOutOfMemory;
        events_[count_++] = e;
        return Steinberg::kResultOk;
    }

private:
    std::array<Steinberg::Vst::Event, kMaxEvents> events_{};
    size_t count_{0};
};

// ---------------------------------------------------------------------------
// Preallocated RT-safe IParameterChanges
// ---------------------------------------------------------------------------
class RtParamValueQueue final : public Steinberg::Vst::IParamValueQueue {
public:
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IParamValueQueue::iid)) {
            *obj = static_cast<Steinberg::Vst::IParamValueQueue*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    void reset(Steinberg::Vst::ParamID id) noexcept {
        paramId_ = id;
        count_ = 0;
    }

    Steinberg::Vst::ParamID PLUGIN_API getParameterId() override { return paramId_; }
    Steinberg::int32 PLUGIN_API getPointCount() override { return static_cast<Steinberg::int32>(count_); }

    Steinberg::tresult PLUGIN_API getPoint(Steinberg::int32 index,
                                           Steinberg::int32& sampleOffset,
                                           Steinberg::Vst::ParamValue& value) override {
        if (index < 0 || static_cast<size_t>(index) >= count_) return Steinberg::kInvalidArgument;
        sampleOffset = offsets_[static_cast<size_t>(index)];
        value = values_[static_cast<size_t>(index)];
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API addPoint(Steinberg::int32 sampleOffset,
                                           Steinberg::Vst::ParamValue value,
                                           Steinberg::int32& index) override {
        if (count_ >= kMaxPoints) return Steinberg::kOutOfMemory;
        index = static_cast<Steinberg::int32>(count_);
        offsets_[count_] = sampleOffset;
        values_[count_] = value;
        ++count_;
        return Steinberg::kResultOk;
    }

private:
    static constexpr size_t kMaxPoints = 64;
    Steinberg::Vst::ParamID paramId_{0};
    std::array<Steinberg::int32, kMaxPoints> offsets_{};
    std::array<Steinberg::Vst::ParamValue, kMaxPoints> values_{};
    size_t count_{0};
};

class RtParameterChanges final : public Steinberg::Vst::IParameterChanges {
public:
    static constexpr size_t kMaxQueues = 128;

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IParameterChanges::iid)) {
            *obj = static_cast<Steinberg::Vst::IParameterChanges*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    void clear() noexcept { count_ = 0; }

    Steinberg::int32 PLUGIN_API getParameterCount() override { return static_cast<Steinberg::int32>(count_); }

    Steinberg::Vst::IParamValueQueue* PLUGIN_API getParameterData(Steinberg::int32 index) override {
        if (index < 0 || static_cast<size_t>(index) >= count_) return nullptr;
        return &queues_[static_cast<size_t>(index)];
    }

    Steinberg::Vst::IParamValueQueue* PLUGIN_API addParameterData(const Steinberg::Vst::ParamID& id,
                                                                  Steinberg::int32& index) override {
        for (size_t i = 0; i < count_; ++i) {
            if (queues_[i].getParameterId() == id) {
                index = static_cast<Steinberg::int32>(i);
                return &queues_[i];
            }
        }
        if (count_ >= kMaxQueues) return nullptr;
        index = static_cast<Steinberg::int32>(count_);
        queues_[count_].reset(id);
        return &queues_[count_++];
    }

private:
    std::array<RtParamValueQueue, kMaxQueues> queues_{};
    size_t count_{0};
};

struct PendingParamChange {
    uint32_t paramId{0};
    double value{0.0};
    int32_t sampleOffset{0};
};

// ---------------------------------------------------------------------------
// IComponentHandler + IComponentHandler2 (forwards GUI performEdit -> RT SPSC queue
// and dynamic kLatencyChanged -> AudioGraph PDC recalculation)
// ---------------------------------------------------------------------------
class AtlasComponentHandler final
    : public Steinberg::Vst::IComponentHandler,
      public Steinberg::Vst::IComponentHandler2 {
public:
    using PerformEditFn = std::function<void(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue)>;
    using RestartFn = std::function<void(Steinberg::int32)>;

    AtlasComponentHandler(PerformEditFn onPerform, RestartFn onRestart)
        : onPerform_(std::move(onPerform)), onRestart_(std::move(onRestart)) {}

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IComponentHandler::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IComponentHandler*>(this);
            return Steinberg::kResultOk;
        }
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IComponentHandler2::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IComponentHandler2*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refCount_; }
    Steinberg::uint32 PLUGIN_API release() override {
        const auto r = --refCount_;
        if (r == 0) delete this;
        return r;
    }

    // IComponentHandler
    Steinberg::tresult PLUGIN_API beginEdit(Steinberg::Vst::ParamID) override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API performEdit(Steinberg::Vst::ParamID id,
                                              Steinberg::Vst::ParamValue valueNormalized) override {
        if (onPerform_) onPerform_(id, valueNormalized);
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API endEdit(Steinberg::Vst::ParamID) override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API restartComponent(Steinberg::int32 flags) override {
        if (onRestart_) onRestart_(flags);
        return Steinberg::kResultOk;
    }

    // IComponentHandler2
    Steinberg::tresult PLUGIN_API setDirty(Steinberg::TBool) override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API requestOpenEditor(Steinberg::FIDString) override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API startGroupEdit() override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API finishGroupEdit() override { return Steinberg::kResultOk; }

    void detach() {
        onPerform_ = nullptr;
        onRestart_ = nullptr;
    }

private:
    std::atomic<Steinberg::uint32> refCount_{1};
    PerformEditFn onPerform_;
    RestartFn onRestart_;
};

// ---------------------------------------------------------------------------
// IPlugFrame (dynamic plugin editor resizing)
// ---------------------------------------------------------------------------
class AtlasPlugFrame final : public Steinberg::IPlugFrame {
public:
    using ResizeFn = std::function<void(uint32_t, uint32_t)>;
    explicit AtlasPlugFrame(ResizeFn fn) : onResize_(std::move(fn)) {}

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::IPlugFrame::iid)) {
            addRef();
            *obj = static_cast<Steinberg::IPlugFrame*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return ++refCount_; }
    Steinberg::uint32 PLUGIN_API release() override {
        const auto r = --refCount_;
        if (r == 0) delete this;
        return r;
    }

    Steinberg::tresult PLUGIN_API resizeView(Steinberg::IPlugView* view, Steinberg::ViewRect* newSize) override {
        if (!view || !newSize) return Steinberg::kInvalidArgument;
        const int32_t w = std::max<int32_t>(64, newSize->right - newSize->left);
        const int32_t h = std::max<int32_t>(48, newSize->bottom - newSize->top);
        if (onResize_) onResize_(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
        return view->onSize(newSize);
    }

    void setCallback(ResizeFn fn) { onResize_ = std::move(fn); }

private:
    std::atomic<Steinberg::uint32> refCount_{1};
    ResizeFn onResize_;
};

using GetPluginFactoryFunc = Steinberg::IPluginFactory* (PLUGIN_API*)();
#ifdef _WIN32
using InitDllFunc = bool (*)();
using ExitDllFunc = bool (*)();
#else
using ModuleEntryFunc = bool (*)(void*);
using ModuleExitFunc = bool (*)();
#endif

} // namespace

struct Vst3PluginInstance::Impl {
    static constexpr size_t kMaxBusChannels = 16;

    std::string pluginName{"VST3 Plugin"};
    std::string bundlePath;
    std::string classUidHex;
    std::string lastError;
    bool isInstrument{false};
    bool hasEventInput{false};
    bool offlineMode{false};
    bool active{false};
    bool processing{false};
    SampleRate sampleRate{48000.0};
    BufferSize maxBlockSize{256};

#ifdef _WIN32
    HMODULE moduleHandle{nullptr};
#else
    void* moduleHandle{nullptr};
#endif

    AtlasHostApplication* hostApp{nullptr};
    AtlasComponentHandler* componentHandler{nullptr};
    AtlasPlugFrame* plugFrame{nullptr};
    std::function<void(uint32_t, uint32_t)> editorResizeCb;

    Steinberg::IPluginFactory* factory{nullptr};
    Steinberg::Vst::IComponent* component{nullptr};
    Steinberg::Vst::IAudioProcessor* processor{nullptr};
    Steinberg::Vst::IEditController* controller{nullptr};
    Steinberg::Vst::IConnectionPoint* compConnPoint{nullptr};
    Steinberg::Vst::IConnectionPoint* ctrlConnPoint{nullptr};
    bool connectedPoints{false};
    bool controllerIsComponent{false};
    Steinberg::IPlugView* plugView{nullptr};

    // Parameter metadata & index<->ParamID lookup (built on load, read-only afterwards)
    std::vector<uint32_t> paramIdsByIndex;
    std::unordered_map<uint32_t, size_t> paramIndexById;

    // IMidiMapping [channel 0..15][ctrl 0..129] -> ParamID (-1 if unmapped)
    std::array<std::array<int64_t, 130>, 16> midiControllerMap{};

    // Separate non-aliasing I/O scratch buffers + auxiliary/sidechain buses
    dsp::AudioBuffer inputScratch;
    dsp::AudioBuffer auxInSilentScratch;
    dsp::AudioBuffer auxOutScratch;
    std::vector<Steinberg::Vst::AudioBusBuffers> rtInBuses;
    std::vector<Steinberg::Vst::AudioBusBuffers> rtOutBuses;
    std::vector<std::array<float*, kMaxBusChannels>> rtInChannelPtrs;
    std::vector<std::array<float*, kMaxBusChannels>> rtOutChannelPtrs;
    std::vector<uint32_t> inBusChannelCounts;
    std::vector<uint32_t> outBusChannelCounts;

    RtEventList rtInputEvents;
    RtParameterChanges rtInputParams;
    RtParameterChanges rtOutputParams;
    Steinberg::Vst::ProcessContext rtProcessContext{};
    dsp::TransportContext transportCtx{};

    // Lock-free 256-slot SPSC queues: UI/automation <-> RT (never drops consecutive edits!)
    core::SpscRingBuffer<PendingParamChange> uiToRtParams{256};
    core::SpscRingBuffer<PendingParamChange> rtToUiParams{256};
    std::atomic<bool> latencyChangedPending{false};

    Impl() {
        for (auto& ch : midiControllerMap) ch.fill(-1);
    }

    uint32_t resolveParamId(uint32_t idOrIndex) const noexcept {
        if (paramIndexById.find(idOrIndex) != paramIndexById.end()) {
            return idOrIndex;
        }
        if (idOrIndex < paramIdsByIndex.size()) {
            return paramIdsByIndex[idOrIndex];
        }
        return idOrIndex;
    }

    void rebuildParameterAndMidiMaps() {
        paramIdsByIndex.clear();
        paramIndexById.clear();
        for (auto& ch : midiControllerMap) ch.fill(-1);
        if (!controller) return;

        const Steinberg::int32 count = controller->getParameterCount();
        paramIdsByIndex.reserve(static_cast<size_t>(std::max<Steinberg::int32>(0, count)));
        for (Steinberg::int32 i = 0; i < count; ++i) {
            Steinberg::Vst::ParameterInfo pi{};
            if (controller->getParameterInfo(i, pi) == Steinberg::kResultOk) {
                paramIndexById[pi.id] = paramIdsByIndex.size();
                paramIdsByIndex.push_back(pi.id);
            }
        }

        Steinberg::Vst::IMidiMapping* midiMapping = nullptr;
        if (controller->queryInterface(Steinberg::Vst::IMidiMapping::iid,
                                       reinterpret_cast<void**>(&midiMapping)) == Steinberg::kResultOk &&
            midiMapping) {
            for (int16_t ch = 0; ch < 16; ++ch) {
                for (int16_t cc = 0; cc < 130; ++cc) {
                    Steinberg::Vst::ParamID mappedId = 0;
                    if (midiMapping->getMidiControllerAssignment(0, ch, cc, mappedId) == Steinberg::kResultOk) {
                        midiControllerMap[static_cast<size_t>(ch)][static_cast<size_t>(cc)] =
                            static_cast<int64_t>(mappedId);
                    }
                }
            }
            midiMapping->release();
        }
    }
};

Vst3PluginInstance::Vst3PluginInstance() : impl_(std::make_unique<Impl>()) {}

Vst3PluginInstance::~Vst3PluginInstance() {
    unload();
}

std::string Vst3PluginInstance::resolveModuleBinaryPath(const std::string& bundlePath) {
    std::error_code ec;
    const fs::path p(bundlePath);
    if (fs::is_regular_file(p, ec)) {
        return bundlePath;
    }
    if (fs::is_directory(p, ec)) {
#ifdef _WIN32
        const fs::path archDir = p / "Contents" / "x86_64-win";
        const std::string ext = ".vst3";
#else
        const fs::path archDir = p / "Contents" / "x86_64-linux";
        const std::string ext = ".so";
#endif
        if (fs::is_directory(archDir, ec)) {
            for (const auto& entry : fs::directory_iterator(archDir, ec)) {
                if (entry.is_regular_file(ec) && entry.path().extension() == ext) {
                    return entry.path().string();
                }
            }
        }
    }
    return bundlePath;
}

bool Vst3PluginInstance::load(const std::string& bundlePath, const std::string& classUidHex) {
    unload();
    const std::string binPath = resolveModuleBinaryPath(bundlePath);

#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, binPath.c_str(), -1, nullptr, 0);
    std::wstring wpath(static_cast<size_t>(std::max(0, wlen)), L'\0');
    if (wlen > 0) {
        MultiByteToWideChar(CP_UTF8, 0, binPath.c_str(), -1, wpath.data(), wlen);
    }
    impl_->moduleHandle = LoadLibraryW(wpath.c_str());
    if (!impl_->moduleHandle) {
        impl_->lastError = "LoadLibraryW failed for: " + binPath;
        return false;
    }
    if (auto initFn = reinterpret_cast<InitDllFunc>(GetProcAddress(impl_->moduleHandle, "InitDll"))) {
        if (!initFn()) {
            FreeLibrary(impl_->moduleHandle);
            impl_->moduleHandle = nullptr;
            impl_->lastError = "InitDll() returned false for: " + binPath;
            return false;
        }
    }
    auto getFactory = reinterpret_cast<GetPluginFactoryFunc>(GetProcAddress(impl_->moduleHandle, "GetPluginFactory"));
#else
    impl_->moduleHandle = dlopen(binPath.c_str(), RTLD_LAZY);
    if (!impl_->moduleHandle) {
        const char* err = dlerror();
        impl_->lastError = std::string("dlopen failed: ") + (err ? err : "unknown");
        return false;
    }
    if (auto entryFn = reinterpret_cast<ModuleEntryFunc>(dlsym(impl_->moduleHandle, "ModuleEntry"))) {
        if (!entryFn(impl_->moduleHandle)) {
            dlclose(impl_->moduleHandle);
            impl_->moduleHandle = nullptr;
            impl_->lastError = "ModuleEntry() returned false for: " + binPath;
            return false;
        }
    }
    auto getFactory = reinterpret_cast<GetPluginFactoryFunc>(dlsym(impl_->moduleHandle, "GetPluginFactory"));
#endif

    if (!getFactory) {
        impl_->lastError = "Missing GetPluginFactory symbol in: " + binPath;
        unload();
        return false;
    }

    impl_->factory = getFactory();
    if (!impl_->factory) {
        impl_->lastError = "GetPluginFactory returned null.";
        unload();
        return false;
    }

    Steinberg::TUID targetCid{};
    bool foundClass = false;
    const Steinberg::int32 classCount = impl_->factory->countClasses();

    Steinberg::IPluginFactory2* factory2 = nullptr;
    impl_->factory->queryInterface(Steinberg::IPluginFactory2::iid, reinterpret_cast<void**>(&factory2));

    for (Steinberg::int32 i = 0; i < classCount; ++i) {
        Steinberg::PClassInfo ci{};
        if (impl_->factory->getClassInfo(i, &ci) != Steinberg::kResultOk) continue;
        if (std::strcmp(ci.category, kVstAudioEffectClass) != 0) continue;

        const std::string hex = tuidToHex(ci.cid);
        if (classUidHex.empty() || hex == classUidHex) {
            std::memcpy(targetCid, ci.cid, sizeof(Steinberg::TUID));
            impl_->pluginName = ci.name;
            impl_->bundlePath = bundlePath;
            impl_->classUidHex = hex;
            if (factory2) {
                Steinberg::PClassInfo2 ci2{};
                if (factory2->getClassInfo2(i, &ci2) == Steinberg::kResultOk) {
                    impl_->isInstrument = (std::strstr(ci2.subCategories, "Instrument") != nullptr);
                }
            }
            foundClass = true;
            break;
        }
    }
    if (factory2) factory2->release();

    if (!foundClass) {
        impl_->lastError = "No matching VST3 Audio Module Class found.";
        unload();
        return false;
    }

    if (impl_->factory->createInstance(targetCid, Steinberg::Vst::IComponent::iid,
                                       reinterpret_cast<void**>(&impl_->component)) != Steinberg::kResultOk ||
        !impl_->component) {
        impl_->lastError = "createInstance(IComponent) failed.";
        unload();
        return false;
    }

    impl_->hostApp = new AtlasHostApplication();
    if (impl_->component->initialize(impl_->hostApp) != Steinberg::kResultOk) {
        impl_->lastError = "IComponent::initialize() failed.";
        unload();
        return false;
    }

    if (impl_->component->queryInterface(Steinberg::Vst::IAudioProcessor::iid,
                                         reinterpret_cast<void**>(&impl_->processor)) != Steinberg::kResultOk ||
        !impl_->processor) {
        impl_->lastError = "Component does not expose IAudioProcessor.";
        unload();
        return false;
    }

    // Acquire IEditController (single-component OR separate dual-component architecture)
    if (impl_->component->queryInterface(Steinberg::Vst::IEditController::iid,
                                         reinterpret_cast<void**>(&impl_->controller)) == Steinberg::kResultOk &&
        impl_->controller) {
        impl_->controllerIsComponent = true;
    } else {
        Steinberg::TUID ctrlCid{};
        if (impl_->component->getControllerClassId(ctrlCid) == Steinberg::kResultOk) {
            if (impl_->factory->createInstance(ctrlCid, Steinberg::Vst::IEditController::iid,
                                               reinterpret_cast<void**>(&impl_->controller)) == Steinberg::kResultOk &&
                impl_->controller) {
                if (impl_->controller->initialize(impl_->hostApp) != Steinberg::kResultOk) {
                    impl_->controller->release();
                    impl_->controller = nullptr;
                } else {
                    impl_->controllerIsComponent = false;
                }
            }
        }
    }

    // Install IComponentHandler and connect IConnectionPoint bidirectionally (CRIT-07)
    if (impl_->controller) {
        Impl* rawImpl = impl_.get();
        impl_->componentHandler = new AtlasComponentHandler(
            [rawImpl](Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue valNorm) {
                const double clamped = std::clamp(static_cast<double>(valNorm), 0.0, 1.0);
                (void)rawImpl->uiToRtParams.push(PendingParamChange{static_cast<uint32_t>(id), clamped, 0});
            },
            [rawImpl](Steinberg::int32 flags) {
                if ((flags & (Steinberg::Vst::kLatencyChanged | Steinberg::Vst::kIoChanged)) != 0) {
                    rawImpl->latencyChangedPending.store(true, std::memory_order_release);
                }
                if ((flags & Steinberg::Vst::kMidiCCAssignmentChanged) != 0) {
                    rawImpl->rebuildParameterAndMidiMaps();
                }
            });
        impl_->controller->setComponentHandler(impl_->componentHandler);

        if (!impl_->controllerIsComponent) {
            impl_->component->queryInterface(Steinberg::Vst::IConnectionPoint::iid,
                                             reinterpret_cast<void**>(&impl_->compConnPoint));
            impl_->controller->queryInterface(Steinberg::Vst::IConnectionPoint::iid,
                                              reinterpret_cast<void**>(&impl_->ctrlConnPoint));
            if (impl_->compConnPoint && impl_->ctrlConnPoint) {
                impl_->compConnPoint->connect(impl_->ctrlConnPoint);
                impl_->ctrlConnPoint->connect(impl_->compConnPoint);
                impl_->connectedPoints = true;
            }

            // Steinberg spec: synchronize initial component state into separated controller
            auto* syncStream = new MemoryBStream();
            if (impl_->component->getState(syncStream) == Steinberg::kResultOk && !syncStream->bytes().empty()) {
                syncStream->seek(0, Steinberg::IBStream::kIBSeekSet, nullptr);
                impl_->controller->setComponentState(syncStream);
            }
            syncStream->release();
        }

        impl_->rebuildParameterAndMidiMaps();
    }

    // Query and activate audio/event buses
    impl_->inBusChannelCounts.clear();
    impl_->outBusChannelCounts.clear();
    const Steinberg::int32 numIn = impl_->component->getBusCount(Steinberg::Vst::kAudio, Steinberg::Vst::kInput);
    for (Steinberg::int32 b = 0; b < numIn; ++b) {
        Steinberg::Vst::BusInfo bi{};
        uint32_t ch = 2;
        if (impl_->component->getBusInfo(Steinberg::Vst::kAudio, Steinberg::Vst::kInput, b, bi) == Steinberg::kResultOk) {
            ch = static_cast<uint32_t>(std::clamp<Steinberg::int32>(bi.channelCount, 1, static_cast<Steinberg::int32>(Impl::kMaxBusChannels)));
        }
        impl_->inBusChannelCounts.push_back(ch);
        // Activate main bus 0; keep auxiliary/sidechain buses active or default-active so plugins don't deref null
        impl_->component->activateBus(Steinberg::Vst::kAudio, Steinberg::Vst::kInput, b, b == 0 || (bi.flags & Steinberg::Vst::BusInfo::kDefaultActive) != 0);
    }

    const Steinberg::int32 numOut = impl_->component->getBusCount(Steinberg::Vst::kAudio, Steinberg::Vst::kOutput);
    for (Steinberg::int32 b = 0; b < numOut; ++b) {
        Steinberg::Vst::BusInfo bi{};
        uint32_t ch = 2;
        if (impl_->component->getBusInfo(Steinberg::Vst::kAudio, Steinberg::Vst::kOutput, b, bi) == Steinberg::kResultOk) {
            ch = static_cast<uint32_t>(std::clamp<Steinberg::int32>(bi.channelCount, 1, static_cast<Steinberg::int32>(Impl::kMaxBusChannels)));
        }
        impl_->outBusChannelCounts.push_back(ch);
        impl_->component->activateBus(Steinberg::Vst::kAudio, Steinberg::Vst::kOutput, b, b == 0);
    }

    if (impl_->component->getBusCount(Steinberg::Vst::kEvent, Steinberg::Vst::kInput) > 0) {
        impl_->component->activateBus(Steinberg::Vst::kEvent, Steinberg::Vst::kInput, 0, true);
        impl_->hasEventInput = true;
    }

    impl_->uiToRtParams.reset();
    impl_->rtToUiParams.reset();
    impl_->latencyChangedPending.store(false, std::memory_order_release);
    return true;
}

void Vst3PluginInstance::unload() {
    closeEditor();
    if (impl_->plugFrame) {
        impl_->plugFrame->release();
        impl_->plugFrame = nullptr;
    }
    if (impl_->processor && impl_->processing) {
        impl_->processor->setProcessing(false);
        impl_->processing = false;
    }
    if (impl_->component && impl_->active) {
        impl_->component->setActive(false);
        impl_->active = false;
    }
    if (impl_->connectedPoints && impl_->compConnPoint && impl_->ctrlConnPoint) {
        impl_->compConnPoint->disconnect(impl_->ctrlConnPoint);
        impl_->ctrlConnPoint->disconnect(impl_->compConnPoint);
        impl_->connectedPoints = false;
    }
    if (impl_->ctrlConnPoint) {
        impl_->ctrlConnPoint->release();
        impl_->ctrlConnPoint = nullptr;
    }
    if (impl_->compConnPoint) {
        impl_->compConnPoint->release();
        impl_->compConnPoint = nullptr;
    }
    if (impl_->controller) {
        impl_->controller->setComponentHandler(nullptr);
        if (!impl_->controllerIsComponent) {
            impl_->controller->terminate();
        }
        impl_->controller->release();
        impl_->controller = nullptr;
    }
    if (impl_->componentHandler) {
        impl_->componentHandler->detach();
        impl_->componentHandler->release();
        impl_->componentHandler = nullptr;
    }
    if (impl_->processor) {
        impl_->processor->release();
        impl_->processor = nullptr;
    }
    if (impl_->component) {
        impl_->component->terminate();
        impl_->component->release();
        impl_->component = nullptr;
    }
    if (impl_->factory) {
        impl_->factory->release();
        impl_->factory = nullptr;
    }
    if (impl_->hostApp) {
        impl_->hostApp->release();
        impl_->hostApp = nullptr;
    }
    if (impl_->moduleHandle) {
#ifdef _WIN32
        if (auto exitFn = reinterpret_cast<ExitDllFunc>(GetProcAddress(impl_->moduleHandle, "ExitDll"))) {
            exitFn();
        }
        FreeLibrary(impl_->moduleHandle);
#else
        if (auto exitFn = reinterpret_cast<ModuleExitFunc>(dlsym(impl_->moduleHandle, "ModuleExit"))) {
            exitFn();
        }
        dlclose(impl_->moduleHandle);
#endif
        impl_->moduleHandle = nullptr;
    }
    impl_->bundlePath.clear();
    impl_->classUidHex.clear();
    impl_->paramIdsByIndex.clear();
    impl_->paramIndexById.clear();
}

bool Vst3PluginInstance::isLoaded() const noexcept {
    return impl_->component != nullptr && impl_->processor != nullptr;
}

std::string Vst3PluginInstance::lastError() const { return impl_->lastError; }
std::string Vst3PluginInstance::bundlePath() const { return impl_->bundlePath; }
std::string Vst3PluginInstance::classUidHex() const { return impl_->classUidHex; }
std::string_view Vst3PluginInstance::name() const noexcept { return impl_->pluginName; }
bool Vst3PluginInstance::acceptsMidi() const noexcept { return impl_->hasEventInput || impl_->isInstrument; }
bool Vst3PluginInstance::isInstrument() const noexcept { return impl_->isInstrument; }

void Vst3PluginInstance::setProcessingMode(bool offline) noexcept {
    impl_->offlineMode = offline;
}

void Vst3PluginInstance::setTransportContext(const dsp::TransportContext& ctx) noexcept {
    impl_->transportCtx = ctx;
}

void Vst3PluginInstance::prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) {
    if (!isLoaded()) return;

    impl_->sampleRate = sampleRate;
    impl_->maxBlockSize = std::max<BufferSize>(1, maxBlockSize);
    const ChannelCount mainCh = std::max<ChannelCount>(2, channels);

    if (impl_->processing) {
        impl_->processor->setProcessing(false);
        impl_->processing = false;
    }
    if (impl_->active) {
        impl_->component->setActive(false);
        impl_->active = false;
    }

    // Preallocate non-aliasing input scratch + silent auxiliary/sidechain buffers (CRIT-07)
    impl_->inputScratch.allocate(mainCh, impl_->maxBlockSize);
    impl_->auxInSilentScratch.allocate(static_cast<ChannelCount>(Impl::kMaxBusChannels), impl_->maxBlockSize);
    impl_->auxInSilentScratch.clear(impl_->maxBlockSize);
    impl_->auxOutScratch.allocate(static_cast<ChannelCount>(Impl::kMaxBusChannels), impl_->maxBlockSize);

    const size_t nInBuses = impl_->inBusChannelCounts.size();
    const size_t nOutBuses = std::max<size_t>(1, impl_->outBusChannelCounts.size());
    impl_->rtInBuses.assign(nInBuses, Steinberg::Vst::AudioBusBuffers{});
    impl_->rtInChannelPtrs.assign(nInBuses, std::array<float*, Impl::kMaxBusChannels>{});
    impl_->rtOutBuses.assign(nOutBuses, Steinberg::Vst::AudioBusBuffers{});
    impl_->rtOutChannelPtrs.assign(nOutBuses, std::array<float*, Impl::kMaxBusChannels>{});

    std::vector<Steinberg::Vst::SpeakerArrangement> inArrs(nInBuses,
        (channels == 1) ? Steinberg::Vst::SpeakerArr::kMono : Steinberg::Vst::SpeakerArr::kStereo);
    std::vector<Steinberg::Vst::SpeakerArrangement> outArrs(nOutBuses,
        (channels == 1) ? Steinberg::Vst::SpeakerArr::kMono : Steinberg::Vst::SpeakerArr::kStereo);
    impl_->processor->setBusArrangements(
        inArrs.empty() ? nullptr : inArrs.data(), static_cast<Steinberg::int32>(inArrs.size()),
        outArrs.empty() ? nullptr : outArrs.data(), static_cast<Steinberg::int32>(outArrs.size()));

    // Refresh actual negotiated channel counts per bus
    for (size_t b = 0; b < nInBuses; ++b) {
        Steinberg::Vst::BusInfo bi{};
        if (impl_->component->getBusInfo(Steinberg::Vst::kAudio, Steinberg::Vst::kInput,
                                         static_cast<Steinberg::int32>(b), bi) == Steinberg::kResultOk &&
            bi.channelCount > 0) {
            impl_->inBusChannelCounts[b] = static_cast<uint32_t>(
                std::min<Steinberg::int32>(bi.channelCount, static_cast<Steinberg::int32>(Impl::kMaxBusChannels)));
        }
    }
    for (size_t b = 0; b < impl_->outBusChannelCounts.size(); ++b) {
        Steinberg::Vst::BusInfo bi{};
        if (impl_->component->getBusInfo(Steinberg::Vst::kAudio, Steinberg::Vst::kOutput,
                                         static_cast<Steinberg::int32>(b), bi) == Steinberg::kResultOk &&
            bi.channelCount > 0) {
            impl_->outBusChannelCounts[b] = static_cast<uint32_t>(
                std::min<Steinberg::int32>(bi.channelCount, static_cast<Steinberg::int32>(Impl::kMaxBusChannels)));
        }
    }

    Steinberg::Vst::ProcessSetup setup{};
    setup.processMode = impl_->offlineMode ? Steinberg::Vst::kOffline : Steinberg::Vst::kRealtime;
    setup.symbolicSampleSize = Steinberg::Vst::kSample32;
    setup.maxSamplesPerBlock = static_cast<Steinberg::int32>(impl_->maxBlockSize);
    setup.sampleRate = sampleRate;

    if (impl_->processor->setupProcessing(setup) == Steinberg::kResultOk) {
        impl_->component->setActive(true);
        impl_->active = true;
        impl_->processor->setProcessing(true);
        impl_->processing = true;
    }
}

void Vst3PluginInstance::reset() noexcept {
    if (!isLoaded()) return;
    if (impl_->processing) {
        impl_->processor->setProcessing(false);
        impl_->processor->setProcessing(true);
    }
}

uint32_t Vst3PluginInstance::getLatencySamples() const noexcept {
    if (!isLoaded() || isBypassed()) return 0;
    return static_cast<uint32_t>(impl_->processor->getLatencySamples());
}

bool Vst3PluginInstance::consumeLatencyChanged() noexcept {
    return impl_->latencyChangedPending.exchange(false, std::memory_order_acq_rel);
}

uint32_t Vst3PluginInstance::getParameterCount() const noexcept {
    if (!impl_->controller) return 0;
    return static_cast<uint32_t>(impl_->controller->getParameterCount());
}

uint32_t Vst3PluginInstance::parameterIdAt(uint32_t index) const noexcept {
    if (index < impl_->paramIdsByIndex.size()) return impl_->paramIdsByIndex[index];
    return index;
}

std::string Vst3PluginInstance::formatParameterValue(uint32_t paramId, double normalizedValue) const {
    if (!impl_->controller) return {};
    const uint32_t resolved = impl_->resolveParamId(paramId);
    Steinberg::Vst::String128 str{};
    if (impl_->controller->getParamStringByValue(resolved, std::clamp(normalizedValue, 0.0, 1.0), str) ==
        Steinberg::kResultOk) {
        return utf16ToUtf8Basic(str);
    }
    return {};
}

std::vector<Vst3ParameterInfo> Vst3PluginInstance::parameters() const {
    std::vector<Vst3ParameterInfo> out;
    if (!impl_->controller) return out;
    const Steinberg::int32 count = impl_->controller->getParameterCount();
    out.reserve(static_cast<size_t>(std::max<Steinberg::int32>(0, count)));
    for (Steinberg::int32 i = 0; i < count; ++i) {
        Steinberg::Vst::ParameterInfo pi{};
        if (impl_->controller->getParameterInfo(i, pi) == Steinberg::kResultOk) {
            Vst3ParameterInfo info;
            info.id = pi.id;
            info.title = utf16ToUtf8Basic(pi.title);
            info.units = utf16ToUtf8Basic(pi.units);
            info.defaultNormalized = pi.defaultNormalizedValue;
            info.stepCount = pi.stepCount;
            info.canAutomate = (pi.flags & Steinberg::Vst::ParameterInfo::kCanAutomate) != 0;
            info.isReadOnly = (pi.flags & Steinberg::Vst::ParameterInfo::kIsReadOnly) != 0;
            out.push_back(std::move(info));
        }
    }
    return out;
}

bool Vst3PluginInstance::setParameterNormalized(uint32_t paramId, double value) noexcept {
    if (!isLoaded()) return false;
    const uint32_t resolvedId = impl_->resolveParamId(paramId);
    const double clamped = std::clamp(value, 0.0, 1.0);
    (void)impl_->uiToRtParams.push(PendingParamChange{resolvedId, clamped, 0});
    if (impl_->controller) {
        impl_->controller->setParamNormalized(resolvedId, clamped);
    }
    return true;
}

double Vst3PluginInstance::getParameterNormalized(uint32_t paramId) const noexcept {
    if (!impl_->controller) return 0.0;
    const uint32_t resolvedId = impl_->resolveParamId(paramId);
    return impl_->controller->getParamNormalized(resolvedId);
}

void Vst3PluginInstance::pollUiCallbacks() noexcept {
    PendingParamChange outChg{};
    while (impl_->rtToUiParams.pop(outChg)) {
        if (impl_->controller) {
            impl_->controller->setParamNormalized(outChg.paramId, outChg.value);
        }
    }
}

std::vector<uint8_t> Vst3PluginInstance::saveState() const {
    if (!isLoaded()) return {};
    auto* compStream = new MemoryBStream();
    impl_->component->getState(compStream);
    const auto compBytes = compStream->bytes();
    compStream->release();

    std::vector<uint8_t> ctrlBytes;
    if (impl_->controller && !impl_->controllerIsComponent) {
        auto* ctrlStream = new MemoryBStream();
        impl_->controller->getState(ctrlStream);
        ctrlBytes = ctrlStream->bytes();
        ctrlStream->release();
    }

    std::vector<uint8_t> blob;
    const uint32_t cLen = static_cast<uint32_t>(compBytes.size());
    const uint32_t eLen = static_cast<uint32_t>(ctrlBytes.size());
    blob.resize(8 + compBytes.size() + ctrlBytes.size());
    std::memcpy(blob.data(), &cLen, 4);
    if (cLen > 0) std::memcpy(blob.data() + 4, compBytes.data(), cLen);
    std::memcpy(blob.data() + 4 + cLen, &eLen, 4);
    if (eLen > 0) std::memcpy(blob.data() + 8 + cLen, ctrlBytes.data(), eLen);
    return blob;
}

bool Vst3PluginInstance::loadState(const std::vector<uint8_t>& state) {
    if (!isLoaded() || state.size() < 8) return false;
    uint32_t cLen = 0, eLen = 0;
    std::memcpy(&cLen, state.data(), 4);
    if (8 + cLen > state.size()) return false;
    std::memcpy(&eLen, state.data() + 4 + cLen, 4);
    if (8 + cLen + eLen > state.size()) return false;

    std::vector<uint8_t> compBytes(state.begin() + 4, state.begin() + 4 + cLen);
    auto* compStream = new MemoryBStream(compBytes);
    const bool okComp = (impl_->component->setState(compStream) == Steinberg::kResultOk);
    if (impl_->controller) {
        compStream->seek(0, Steinberg::IBStream::kIBSeekSet, nullptr);
        impl_->controller->setComponentState(compStream);
    }
    compStream->release();

    if (eLen > 0 && impl_->controller && !impl_->controllerIsComponent) {
        std::vector<uint8_t> ctrlBytes(state.begin() + 8 + cLen, state.begin() + 8 + cLen + eLen);
        auto* ctrlStream = new MemoryBStream(std::move(ctrlBytes));
        impl_->controller->setState(ctrlStream);
        ctrlStream->release();
    }
    impl_->latencyChangedPending.store(true, std::memory_order_release);
    return okComp;
}

bool Vst3PluginInstance::openEditor(void* nativeParentHandle) {
    closeEditor();
    if (!impl_->controller || !nativeParentHandle) return false;
    impl_->plugView = impl_->controller->createView(Steinberg::Vst::ViewType::kEditor);
    if (!impl_->plugView) return false;

#ifdef _WIN32
    const char* platformType = Steinberg::kPlatformTypeHWND;
#else
    const char* platformType = Steinberg::kPlatformTypeX11EmbedWindowID;
#endif
    if (impl_->plugView->isPlatformTypeSupported(platformType) != Steinberg::kResultOk) {
        impl_->plugView->release();
        impl_->plugView = nullptr;
        return false;
    }
    if (!impl_->plugFrame) {
        impl_->plugFrame = new AtlasPlugFrame(impl_->editorResizeCb);
    } else {
        impl_->plugFrame->setCallback(impl_->editorResizeCb);
    }
    impl_->plugView->setFrame(impl_->plugFrame);

    if (impl_->plugView->attached(nativeParentHandle, platformType) != Steinberg::kResultOk) {
        impl_->plugView->setFrame(nullptr);
        impl_->plugView->release();
        impl_->plugView = nullptr;
        return false;
    }
    return true;
}

void Vst3PluginInstance::closeEditor() {
    if (impl_->plugView) {
        impl_->plugView->setFrame(nullptr);
        impl_->plugView->removed();
        impl_->plugView->release();
        impl_->plugView = nullptr;
    }
}

bool Vst3PluginInstance::hasEditor() const noexcept {
    return impl_->plugView != nullptr;
}

bool Vst3PluginInstance::getEditorSize(uint32_t& outWidth, uint32_t& outHeight) const {
    if (!impl_->plugView) return false;
    Steinberg::ViewRect rc{};
    if (impl_->plugView->getSize(&rc) != Steinberg::kResultOk) return false;
    const int32_t w = rc.right - rc.left;
    const int32_t h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;
    outWidth = static_cast<uint32_t>(w);
    outHeight = static_cast<uint32_t>(h);
    return true;
}

void Vst3PluginInstance::setEditorResizeCallback(std::function<void(uint32_t, uint32_t)> cb) {
    impl_->editorResizeCb = std::move(cb);
    if (impl_->plugFrame) impl_->plugFrame->setCallback(impl_->editorResizeCb);
}

void Vst3PluginInstance::process(dsp::AudioBuffer& buffer, BufferSize numFrames) noexcept {
    midi::MidiBuffer empty;
    processWithMidi(buffer, empty, numFrames);
}

void Vst3PluginInstance::processWithMidi(dsp::AudioBuffer& buffer,
                                         const midi::MidiBuffer& midiIn,
                                         BufferSize numFrames) noexcept {
    if (!isLoaded() || !impl_->processing || isBypassed() || numFrames == 0) {
        return;
    }
    if (numFrames > impl_->inputScratch.maxFrames()) {
        // Defensive guard: never write past preallocated scratch buffer
        numFrames = impl_->inputScratch.maxFrames();
        if (numFrames == 0) return;
    }

    impl_->rtInputParams.clear();
    impl_->rtOutputParams.clear();

    // 1) Drain all queued parameter changes from UI/IComponentHandler::performEdit/automation (zero loss!)
    PendingParamChange chg{};
    while (impl_->uiToRtParams.pop(chg)) {
        Steinberg::int32 qIdx = 0;
        if (auto* q = impl_->rtInputParams.addParameterData(chg.paramId, qIdx)) {
            Steinberg::int32 ptIdx = 0;
            q->addPoint(std::clamp<Steinberg::int32>(chg.sampleOffset, 0, static_cast<Steinberg::int32>(numFrames - 1)),
                        chg.value, ptIdx);
        }
    }

    // 2) Translate ATLAS MidiBuffer -> VST3 IEventList (NoteOn/NoteOff) + IMidiMapping (CC / PitchBend)
    impl_->rtInputEvents.clear();
    for (size_t i = 0; i < midiIn.size(); ++i) {
        const auto& ev = midiIn[i];
        const Steinberg::int32 sampleOff = std::clamp<Steinberg::int32>(
            static_cast<Steinberg::int32>(ev.sampleOffset), 0, static_cast<Steinberg::int32>(numFrames - 1));
        if (ev.isNoteOn()) {
            Steinberg::Vst::Event ve{};
            ve.busIndex = 0;
            ve.sampleOffset = sampleOff;
            ve.type = Steinberg::Vst::Event::kNoteOnEvent;
            ve.noteOn.channel = ev.channel();
            ve.noteOn.pitch = ev.pitch();
            ve.noteOn.velocity = static_cast<float>(ev.velocity()) / 127.0f;
            ve.noteOn.noteId = -1;
            impl_->rtInputEvents.addEvent(ve);
        } else if (ev.isNoteOff()) {
            Steinberg::Vst::Event ve{};
            ve.busIndex = 0;
            ve.sampleOffset = sampleOff;
            ve.type = Steinberg::Vst::Event::kNoteOffEvent;
            ve.noteOff.channel = ev.channel();
            ve.noteOff.pitch = ev.pitch();
            ve.noteOff.velocity = static_cast<float>(ev.velocity()) / 127.0f;
            ve.noteOff.noteId = -1;
            impl_->rtInputEvents.addEvent(ve);
        } else if (ev.isControlChange()) {
            const uint8_t ch = ev.channel() & 0x0Fu;
            const uint8_t cc = ev.data1 & 0x7Fu;
            const int64_t mappedId = impl_->midiControllerMap[ch][cc];
            if (mappedId >= 0) {
                Steinberg::int32 qIdx = 0;
                if (auto* q = impl_->rtInputParams.addParameterData(static_cast<Steinberg::Vst::ParamID>(mappedId), qIdx)) {
                    Steinberg::int32 ptIdx = 0;
                    q->addPoint(sampleOff, static_cast<double>(ev.data2 & 0x7Fu) / 127.0, ptIdx);
                }
            }
        } else if (ev.isPitchBend()) {
            const uint8_t ch = ev.channel() & 0x0Fu;
            const int64_t mappedId = impl_->midiControllerMap[ch][Steinberg::Vst::kPitchBend];
            if (mappedId >= 0) {
                const uint16_t val14 = static_cast<uint16_t>((ev.data1 & 0x7Fu) | ((ev.data2 & 0x7Fu) << 7));
                Steinberg::int32 qIdx = 0;
                if (auto* q = impl_->rtInputParams.addParameterData(static_cast<Steinberg::Vst::ParamID>(mappedId), qIdx)) {
                    Steinberg::int32 ptIdx = 0;
                    q->addPoint(sampleOff, static_cast<double>(val14) / 16383.0, ptIdx);
                }
            }
        }
    }

    // 3) Populate non-aliasing input bus buffers (copy `buffer` -> `inputScratch`, silent sidechains)
    const ChannelCount bufCh = buffer.channels();
    for (ChannelCount c = 0; c < bufCh && c < impl_->inputScratch.channels(); ++c) {
        std::memcpy(impl_->inputScratch.channelData(c), buffer.channelData(c), numFrames * sizeof(float));
    }
    for (ChannelCount c = bufCh; c < impl_->inputScratch.channels(); ++c) {
        std::memset(impl_->inputScratch.channelData(c), 0, numFrames * sizeof(float));
    }

    for (size_t b = 0; b < impl_->rtInBuses.size(); ++b) {
        const uint32_t busCh = impl_->inBusChannelCounts[b];
        auto& ptrs = impl_->rtInChannelPtrs[b];
        if (b == 0 && !impl_->isInstrument) {
            for (uint32_t c = 0; c < busCh; ++c) {
                const ChannelCount srcC = std::min<ChannelCount>(c, impl_->inputScratch.channels() - 1);
                ptrs[c] = impl_->inputScratch.channelData(srcC);
            }
            impl_->rtInBuses[b].silenceFlags = 0;
        } else {
            for (uint32_t c = 0; c < busCh; ++c) {
                ptrs[c] = impl_->auxInSilentScratch.channelData(c % impl_->auxInSilentScratch.channels());
            }
            impl_->rtInBuses[b].silenceFlags = (busCh >= 64) ? ~0ull : ((1ull << busCh) - 1ull);
        }
        impl_->rtInBuses[b].numChannels = static_cast<Steinberg::int32>(busCh);
        impl_->rtInBuses[b].channelBuffers32 = ptrs.data();
    }

    // 4) Populate output bus buffers (bus 0 -> `buffer`, auxiliary buses -> `auxOutScratch`)
    for (size_t b = 0; b < impl_->rtOutBuses.size(); ++b) {
        const uint32_t busCh = (b < impl_->outBusChannelCounts.size())
                                   ? impl_->outBusChannelCounts[b]
                                   : static_cast<uint32_t>(bufCh);
        auto& ptrs = impl_->rtOutChannelPtrs[b];
        if (b == 0) {
            const uint32_t effCh = std::min<uint32_t>(busCh, static_cast<uint32_t>(Impl::kMaxBusChannels));
            for (uint32_t c = 0; c < effCh; ++c) {
                if (c < bufCh) {
                    ptrs[c] = buffer.channelData(c);
                } else {
                    ptrs[c] = impl_->auxOutScratch.channelData(c % impl_->auxOutScratch.channels());
                }
            }
            impl_->rtOutBuses[b].numChannels = static_cast<Steinberg::int32>(effCh);
        } else {
            for (uint32_t c = 0; c < busCh; ++c) {
                ptrs[c] = impl_->auxOutScratch.channelData(c % impl_->auxOutScratch.channels());
            }
            impl_->rtOutBuses[b].numChannels = static_cast<Steinberg::int32>(busCh);
        }
        impl_->rtOutBuses[b].silenceFlags = 0;
        impl_->rtOutBuses[b].channelBuffers32 = ptrs.data();
    }

    // 5) Populate Steinberg::Vst::ProcessContext (tempo, time signature, musical bars/beats, sample clock)
    auto& pctx = impl_->rtProcessContext;
    pctx = Steinberg::Vst::ProcessContext{};
    pctx.sampleRate = impl_->transportCtx.sampleRate > 0.0 ? impl_->transportCtx.sampleRate : impl_->sampleRate;
    pctx.projectTimeSamples = static_cast<Steinberg::Vst::TSamples>(impl_->transportCtx.projectTimeSamples);
    pctx.continousTimeSamples = pctx.projectTimeSamples;
    pctx.projectTimeMusic = impl_->transportCtx.projectTimeQuarterNotes;
    pctx.barPositionMusic = impl_->transportCtx.barPositionQuarterNotes;
    pctx.tempo = impl_->transportCtx.tempoBpm > 0.0 ? impl_->transportCtx.tempoBpm : 120.0;
    pctx.timeSigNumerator = impl_->transportCtx.timeSigNumerator > 0 ? impl_->transportCtx.timeSigNumerator : 4;
    pctx.timeSigDenominator = impl_->transportCtx.timeSigDenominator > 0 ? impl_->transportCtx.timeSigDenominator : 4;
    pctx.systemTime = static_cast<Steinberg::int64>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    pctx.state = Steinberg::Vst::ProcessContext::kTempoValid |
                 Steinberg::Vst::ProcessContext::kTimeSigValid |
                 Steinberg::Vst::ProcessContext::kProjectTimeMusicValid |
                 Steinberg::Vst::ProcessContext::kBarPositionValid |
                 Steinberg::Vst::ProcessContext::kContTimeValid |
                 Steinberg::Vst::ProcessContext::kSystemTimeValid;
    if (impl_->transportCtx.isPlaying) pctx.state |= Steinberg::Vst::ProcessContext::kPlaying;
    if (impl_->transportCtx.isRecording) pctx.state |= Steinberg::Vst::ProcessContext::kRecording;

    Steinberg::Vst::ProcessData data{};
    data.processMode = impl_->offlineMode ? Steinberg::Vst::kOffline : Steinberg::Vst::kRealtime;
    data.symbolicSampleSize = Steinberg::Vst::kSample32;
    data.numSamples = static_cast<Steinberg::int32>(numFrames);
    data.numInputs = static_cast<Steinberg::int32>(impl_->rtInBuses.size());
    data.numOutputs = static_cast<Steinberg::int32>(impl_->rtOutBuses.size());
    data.inputs = impl_->rtInBuses.empty() ? nullptr : impl_->rtInBuses.data();
    data.outputs = impl_->rtOutBuses.empty() ? nullptr : impl_->rtOutBuses.data();
    data.inputParameterChanges = &impl_->rtInputParams;
    data.outputParameterChanges = &impl_->rtOutputParams;
    data.inputEvents = &impl_->rtInputEvents;
    data.outputEvents = nullptr;
    data.processContext = &pctx;

    impl_->processor->process(data);

    // If a mono VST3 effect only wrote channel 0 on a stereo track buffer, mirror channel 0 -> channel 1
    if (!impl_->rtOutBuses.empty() && impl_->rtOutBuses[0].numChannels == 1 && bufCh >= 2) {
        std::memcpy(buffer.channelData(1), buffer.channelData(0), numFrames * sizeof(float));
    }

    // 6) Forward any DSP->Controller output parameter updates (e.g. GR meters) into non-blocking SPSC queue
    const Steinberg::int32 outParamCount = impl_->rtOutputParams.getParameterCount();
    for (Steinberg::int32 i = 0; i < outParamCount; ++i) {
        if (auto* q = impl_->rtOutputParams.getParameterData(i)) {
            const Steinberg::int32 pts = q->getPointCount();
            if (pts > 0) {
                Steinberg::int32 off = 0;
                Steinberg::Vst::ParamValue val = 0.0;
                if (q->getPoint(pts - 1, off, val) == Steinberg::kResultOk) {
                    (void)impl_->rtToUiParams.push(PendingParamChange{q->getParameterId(), val, off});
                }
            }
        }
    }
}

} // namespace atlas::vst3
