#include "atlas/vst3/vst3_host.hpp"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivsthostapplication.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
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
#include <cstdio>
#include <cstring>
#include <filesystem>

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
        out.push_back(src[i] < 128 ? static_cast<char>(src[i]) : '?');
    }
    return out;
}

// ---------------------------------------------------------------------------
// Minimal compliant IHostApplication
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
    Steinberg::tresult PLUGIN_API createInstance(Steinberg::TUID /*cid*/, Steinberg::TUID /*_iid*/, void** obj) override {
        *obj = nullptr;
        return Steinberg::kNotImplemented;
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
    static constexpr size_t kMaxPoints = 32;
    Steinberg::Vst::ParamID paramId_{0};
    std::array<Steinberg::int32, kMaxPoints> offsets_{};
    std::array<Steinberg::Vst::ParamValue, kMaxPoints> values_{};
    size_t count_{0};
};

class RtParameterChanges final : public Steinberg::Vst::IParameterChanges {
public:
    static constexpr size_t kMaxQueues = 64;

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
    Steinberg::IPluginFactory* factory{nullptr};
    Steinberg::Vst::IComponent* component{nullptr};
    Steinberg::Vst::IAudioProcessor* processor{nullptr};
    Steinberg::Vst::IEditController* controller{nullptr};
    bool controllerIsComponent{false};
    Steinberg::IPlugView* plugView{nullptr};

    RtEventList rtInputEvents;
    RtParameterChanges rtInputParams;
    RtParameterChanges rtOutputParams;

    // Preallocated pending parameter changes pushed from UI/automation -> RT
    std::atomic<bool> hasPendingParam{false};
    std::atomic<uint32_t> pendingParamId{0};
    std::atomic<double> pendingParamVal{0.0};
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
        initFn();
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
        entryFn(impl_->moduleHandle);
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

    // Find requested Audio Module Class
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

    // Acquire IEditController (either single-component or separate controller class)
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
                impl_->controller->initialize(impl_->hostApp);
                impl_->controllerIsComponent = false;
            }
        }
    }

    // Activate main audio input/output buses and event input bus if present
    if (impl_->component->getBusCount(Steinberg::Vst::kAudio, Steinberg::Vst::kInput) > 0) {
        impl_->component->activateBus(Steinberg::Vst::kAudio, Steinberg::Vst::kInput, 0, true);
    }
    if (impl_->component->getBusCount(Steinberg::Vst::kAudio, Steinberg::Vst::kOutput) > 0) {
        impl_->component->activateBus(Steinberg::Vst::kAudio, Steinberg::Vst::kOutput, 0, true);
    }
    if (impl_->component->getBusCount(Steinberg::Vst::kEvent, Steinberg::Vst::kInput) > 0) {
        impl_->component->activateBus(Steinberg::Vst::kEvent, Steinberg::Vst::kInput, 0, true);
        impl_->hasEventInput = true;
    }

    return true;
}

void Vst3PluginInstance::unload() {
    closeEditor();
    if (impl_->processor && impl_->processing) {
        impl_->processor->setProcessing(false);
        impl_->processing = false;
    }
    if (impl_->component && impl_->active) {
        impl_->component->setActive(false);
        impl_->active = false;
    }
    if (impl_->controller) {
        if (!impl_->controllerIsComponent) {
            impl_->controller->terminate();
        }
        impl_->controller->release();
        impl_->controller = nullptr;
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

void Vst3PluginInstance::prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) {
    if (!isLoaded()) return;

    impl_->sampleRate = sampleRate;
    impl_->maxBlockSize = maxBlockSize;

    if (impl_->processing) {
        impl_->processor->setProcessing(false);
        impl_->processing = false;
    }
    if (impl_->active) {
        impl_->component->setActive(false);
        impl_->active = false;
    }

    Steinberg::Vst::SpeakerArrangement arr =
        (channels == 1) ? Steinberg::Vst::SpeakerArr::kMono : Steinberg::Vst::SpeakerArr::kStereo;
    const Steinberg::int32 numIn = impl_->component->getBusCount(Steinberg::Vst::kAudio, Steinberg::Vst::kInput);
    const Steinberg::int32 numOut = impl_->component->getBusCount(Steinberg::Vst::kAudio, Steinberg::Vst::kOutput);
    impl_->processor->setBusArrangements(numIn > 0 ? &arr : nullptr, numIn > 0 ? 1 : 0,
                                         numOut > 0 ? &arr : nullptr, numOut > 0 ? 1 : 0);

    Steinberg::Vst::ProcessSetup setup{};
    setup.processMode = impl_->offlineMode ? Steinberg::Vst::kOffline : Steinberg::Vst::kRealtime;
    setup.symbolicSampleSize = Steinberg::Vst::kSample32;
    setup.maxSamplesPerBlock = static_cast<Steinberg::int32>(maxBlockSize);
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

uint32_t Vst3PluginInstance::getParameterCount() const noexcept {
    if (!impl_->controller) return 0;
    return static_cast<uint32_t>(impl_->controller->getParameterCount());
}

std::vector<Vst3ParameterInfo> Vst3PluginInstance::parameters() const {
    std::vector<Vst3ParameterInfo> out;
    if (!impl_->controller) return out;
    const Steinberg::int32 count = impl_->controller->getParameterCount();
    for (Steinberg::int32 i = 0; i < count; ++i) {
        Steinberg::Vst::ParameterInfo pi{};
        if (impl_->controller->getParameterInfo(i, pi) == Steinberg::kResultOk) {
            Vst3ParameterInfo info;
            info.id = pi.id;
            info.title = utf16ToUtf8Basic(pi.title);
            info.defaultNormalized = pi.defaultNormalizedValue;
            info.canAutomate = (pi.flags & Steinberg::Vst::ParameterInfo::kCanAutomate) != 0;
            out.push_back(std::move(info));
        }
    }
    return out;
}

bool Vst3PluginInstance::setParameterNormalized(uint32_t paramId, double value) noexcept {
    if (!isLoaded()) return false;
    const double clamped = std::clamp(value, 0.0, 1.0);
    impl_->pendingParamId.store(paramId, std::memory_order_relaxed);
    impl_->pendingParamVal.store(clamped, std::memory_order_relaxed);
    impl_->hasPendingParam.store(true, std::memory_order_release);
    if (impl_->controller) {
        impl_->controller->setParamNormalized(paramId, clamped);
    }
    return true;
}

double Vst3PluginInstance::getParameterNormalized(uint32_t paramId) const noexcept {
    if (!impl_->controller) return 0.0;
    return impl_->controller->getParamNormalized(paramId);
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

    // Pack as: [uint32 compLen][compBytes][uint32 ctrlLen][ctrlBytes]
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
    if (impl_->plugView->isPlatformTypeSupported(platformType) != Steinberg::kResultOk ||
        impl_->plugView->attached(nativeParentHandle, platformType) != Steinberg::kResultOk) {
        impl_->plugView->release();
        impl_->plugView = nullptr;
        return false;
    }
    return true;
}

void Vst3PluginInstance::closeEditor() {
    if (impl_->plugView) {
        impl_->plugView->removed();
        impl_->plugView->release();
        impl_->plugView = nullptr;
    }
}

bool Vst3PluginInstance::hasEditor() const noexcept {
    return impl_->plugView != nullptr;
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

    // Translate ATLAS MidiBuffer -> VST3 RT EventList (zero allocations)
    impl_->rtInputEvents.clear();
    for (size_t i = 0; i < midiIn.size(); ++i) {
        const auto& ev = midiIn[i];
        Steinberg::Vst::Event ve{};
        ve.busIndex = 0;
        ve.sampleOffset = static_cast<Steinberg::int32>(ev.sampleOffset);
        if (ev.isNoteOn()) {
            ve.type = Steinberg::Vst::Event::kNoteOnEvent;
            ve.noteOn.channel = ev.channel();
            ve.noteOn.pitch = ev.pitch();
            ve.noteOn.velocity = static_cast<float>(ev.velocity()) / 127.0f;
            ve.noteOn.noteId = -1;
            impl_->rtInputEvents.addEvent(ve);
        } else if (ev.isNoteOff()) {
            ve.type = Steinberg::Vst::Event::kNoteOffEvent;
            ve.noteOff.channel = ev.channel();
            ve.noteOff.pitch = ev.pitch();
            ve.noteOff.velocity = static_cast<float>(ev.velocity()) / 127.0f;
            ve.noteOff.noteId = -1;
            impl_->rtInputEvents.addEvent(ve);
        }
    }

    impl_->rtInputParams.clear();
    impl_->rtOutputParams.clear();
    if (impl_->hasPendingParam.exchange(false, std::memory_order_acq_rel)) {
        Steinberg::int32 qIdx = 0;
        if (auto* q = impl_->rtInputParams.addParameterData(impl_->pendingParamId.load(std::memory_order_relaxed), qIdx)) {
            Steinberg::int32 ptIdx = 0;
            q->addPoint(0, impl_->pendingParamVal.load(std::memory_order_relaxed), ptIdx);
        }
    }

    Steinberg::Vst::AudioBusBuffers bus{};
    bus.numChannels = static_cast<Steinberg::int32>(buffer.channels());
    bus.silenceFlags = 0;
    bus.channelBuffers32 = buffer.rawChannelPointers();

    Steinberg::Vst::ProcessData data{};
    data.processMode = impl_->offlineMode ? Steinberg::Vst::kOffline : Steinberg::Vst::kRealtime;
    data.symbolicSampleSize = Steinberg::Vst::kSample32;
    data.numSamples = static_cast<Steinberg::int32>(numFrames);
    data.numInputs = impl_->isInstrument ? 0 : 1;
    data.numOutputs = 1;
    data.inputs = impl_->isInstrument ? nullptr : &bus;
    data.outputs = &bus;
    data.inputParameterChanges = &impl_->rtInputParams;
    data.outputParameterChanges = &impl_->rtOutputParams;
    data.inputEvents = &impl_->rtInputEvents;
    data.outputEvents = nullptr;

    impl_->processor->process(data);
}

} // namespace atlas::vst3
