// Real Steinberg VST3 (SDK 3.8.1 MIT) Reference Plugin Module for JMC Studio ATLAS.
// Exports two genuine VST3 Audio Module Classes:
//   1) AtlasRefGainDelay (Fx|Delay): 128-sample real PDC delay + automatable Gain param + IBStream state
//   2) AtlasRefSynth     (Instrument|Synth): real MIDI IEventList polyphonic synth + automatable Level + IBStream state

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/vstspeaker.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

#ifdef _WIN32
#define ATLAS_VST3_EXPORT extern "C" __declspec(dllexport)
#else
#define ATLAS_VST3_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

constexpr Steinberg::TUID kGainDelayCid = {
    0x41, 0x54, 0x4C, 0x53, 0x47, 0x41, 0x49, 0x4E,
    0x44, 0x45, 0x4C, 0x41, 0x59, 0x30, 0x30, 0x31
};

constexpr Steinberg::TUID kSynthCid = {
    0x41, 0x54, 0x4C, 0x53, 0x53, 0x59, 0x4E, 0x54,
    0x48, 0x56, 0x53, 0x54, 0x33, 0x30, 0x30, 0x32
};

void copyStr128(Steinberg::Vst::String128 dst, const char* src) {
    size_t i = 0;
    for (; src[i] != '\0' && i < 127; ++i) {
        dst[i] = static_cast<Steinberg::Vst::TChar>(src[i]);
    }
    dst[i] = 0;
}

// ============================================================================
// 1. AtlasRefGainDelay — Real VST3 Effect (128-sample PDC + Automatable Gain + State)
// ============================================================================
class AtlasRefGainDelay final
    : public Steinberg::Vst::IComponent,
      public Steinberg::Vst::IAudioProcessor,
      public Steinberg::Vst::IEditController {
public:
    static constexpr Steinberg::uint32 kLatency = 128;
    static constexpr Steinberg::Vst::ParamID kParamGainId = 100;

    // FUnknown
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::IPluginBase::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IComponent::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IComponent*>(this);
            return Steinberg::kResultOk;
        }
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IAudioProcessor::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IAudioProcessor*>(this);
            return Steinberg::kResultOk;
        }
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IEditController::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IEditController*>(this);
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

    // IPluginBase
    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown*) override {
        delayL_.assign(kLatency + 1, 0.0f);
        delayR_.assign(kLatency + 1, 0.0f);
        writeIdx_ = 0;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API terminate() override { return Steinberg::kResultOk; }

    // IComponent
    Steinberg::tresult PLUGIN_API getControllerClassId(Steinberg::TUID) override { return Steinberg::kNotImplemented; }
    Steinberg::tresult PLUGIN_API setIoMode(Steinberg::Vst::IoMode) override { return Steinberg::kResultOk; }
    Steinberg::int32 PLUGIN_API getBusCount(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection) override {
        return type == Steinberg::Vst::kAudio ? 1 : 0;
    }
    Steinberg::tresult PLUGIN_API getBusInfo(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection dir,
                                             Steinberg::int32 index, Steinberg::Vst::BusInfo& bus) override {
        if (type != Steinberg::Vst::kAudio || index != 0) return Steinberg::kInvalidArgument;
        bus.mediaType = type;
        bus.direction = dir;
        bus.channelCount = 2;
        copyStr128(bus.name, dir == Steinberg::Vst::kInput ? "Stereo In" : "Stereo Out");
        bus.busType = Steinberg::Vst::kMain;
        bus.flags = Steinberg::Vst::BusInfo::kDefaultActive;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getRoutingInfo(Steinberg::Vst::RoutingInfo&, Steinberg::Vst::RoutingInfo&) override {
        return Steinberg::kNotImplemented;
    }
    Steinberg::tresult PLUGIN_API activateBus(Steinberg::Vst::MediaType, Steinberg::Vst::BusDirection,
                                              Steinberg::int32, Steinberg::TBool) override {
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setActive(Steinberg::TBool state) override {
        if (!state) {
            std::fill(delayL_.begin(), delayL_.end(), 0.0f);
            std::fill(delayR_.begin(), delayR_.end(), 0.0f);
            writeIdx_ = 0;
        }
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream* state) override {
        if (!state) return Steinberg::kInvalidArgument;
        float g = 1.0f;
        Steinberg::int32 readBytes = 0;
        if (state->read(&g, sizeof(float), &readBytes) == Steinberg::kResultOk && readBytes == sizeof(float)) {
            gain_.store(std::clamp(g, 0.0f, 1.0f), std::memory_order_release);
            return Steinberg::kResultOk;
        }
        return Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream* state) override {
        if (!state) return Steinberg::kInvalidArgument;
        float g = gain_.load(std::memory_order_acquire);
        Steinberg::int32 written = 0;
        return state->write(&g, sizeof(float), &written);
    }

    // IAudioProcessor
    Steinberg::tresult PLUGIN_API setBusArrangements(Steinberg::Vst::SpeakerArrangement*, Steinberg::int32,
                                                     Steinberg::Vst::SpeakerArrangement*, Steinberg::int32) override {
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getBusArrangement(Steinberg::Vst::BusDirection, Steinberg::int32,
                                                    Steinberg::Vst::SpeakerArrangement& arr) override {
        arr = Steinberg::Vst::SpeakerArr::kStereo;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API canProcessSampleSize(Steinberg::int32 symbolicSampleSize) override {
        return symbolicSampleSize == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue : Steinberg::kResultFalse;
    }
    Steinberg::uint32 PLUGIN_API getLatencySamples() override { return kLatency; }
    Steinberg::tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup&) override {
        std::fill(delayL_.begin(), delayL_.end(), 0.0f);
        std::fill(delayR_.begin(), delayR_.end(), 0.0f);
        writeIdx_ = 0;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setProcessing(Steinberg::TBool state) override {
        if (!state) {
            std::fill(delayL_.begin(), delayL_.end(), 0.0f);
            std::fill(delayR_.begin(), delayR_.end(), 0.0f);
            writeIdx_ = 0;
        }
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API process(Steinberg::Vst::ProcessData& data) override {
        if (data.inputParameterChanges) {
            const Steinberg::int32 count = data.inputParameterChanges->getParameterCount();
            for (Steinberg::int32 i = 0; i < count; ++i) {
                if (auto* q = data.inputParameterChanges->getParameterData(i)) {
                    if (q->getParameterId() == kParamGainId && q->getPointCount() > 0) {
                        Steinberg::int32 off = 0;
                        Steinberg::Vst::ParamValue val = 1.0;
                        q->getPoint(q->getPointCount() - 1, off, val);
                        gain_.store(static_cast<float>(std::clamp(val, 0.0, 1.0)), std::memory_order_release);
                    }
                }
            }
        }
        if (data.numOutputs == 0 || !data.outputs || !data.outputs[0].channelBuffers32) {
            return Steinberg::kResultOk;
        }
        const float g = gain_.load(std::memory_order_acquire);
        const Steinberg::int32 n = data.numSamples;
        const size_t cap = delayL_.size();
        float* inL = (data.numInputs > 0 && data.inputs && data.inputs[0].channelBuffers32)
                         ? data.inputs[0].channelBuffers32[0]
                         : data.outputs[0].channelBuffers32[0];
        float* inR = (data.numInputs > 0 && data.inputs && data.inputs[0].numChannels > 1)
                         ? data.inputs[0].channelBuffers32[1]
                         : inL;
        float* outL = data.outputs[0].channelBuffers32[0];
        float* outR = data.outputs[0].numChannels > 1 ? data.outputs[0].channelBuffers32[1] : nullptr;

        for (Steinberg::int32 i = 0; i < n; ++i) {
            const size_t readIdx = (writeIdx_ + cap - kLatency) % cap;
            const float xL = inL[i];
            const float xR = inR[i];
            const float yL = delayL_[readIdx] * g;
            const float yR = delayR_[readIdx] * g;
            delayL_[writeIdx_] = xL;
            delayR_[writeIdx_] = xR;
            outL[i] = yL;
            if (outR) outR[i] = yR;
            writeIdx_ = (writeIdx_ + 1) % cap;
        }
        return Steinberg::kResultOk;
    }
    Steinberg::uint32 PLUGIN_API getTailSamples() override { return kLatency; }

    // IEditController
    Steinberg::tresult PLUGIN_API setComponentState(Steinberg::IBStream* state) override { return setState(state); }
    Steinberg::int32 PLUGIN_API getParameterCount() override { return 1; }
    Steinberg::tresult PLUGIN_API getParameterInfo(Steinberg::int32 paramIndex, Steinberg::Vst::ParameterInfo& info) override {
        if (paramIndex != 0) return Steinberg::kInvalidArgument;
        info = Steinberg::Vst::ParameterInfo{};
        info.id = kParamGainId;
        copyStr128(info.title, "Gain");
        copyStr128(info.shortTitle, "Gain");
        copyStr128(info.units, "lin");
        info.defaultNormalizedValue = 1.0;
        info.flags = Steinberg::Vst::ParameterInfo::kCanAutomate;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getParamStringByValue(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue,
                                                        Steinberg::Vst::String128 s) override {
        copyStr128(s, "1.0");
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getParamValueByString(Steinberg::Vst::ParamID, Steinberg::Vst::TChar*,
                                                        Steinberg::Vst::ParamValue& v) override {
        v = 1.0;
        return Steinberg::kResultOk;
    }
    Steinberg::Vst::ParamValue PLUGIN_API normalizedParamToPlain(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue v) override { return v; }
    Steinberg::Vst::ParamValue PLUGIN_API plainParamToNormalized(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue v) override { return v; }
    Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized(Steinberg::Vst::ParamID id) override {
        return id == kParamGainId ? static_cast<double>(gain_.load(std::memory_order_acquire)) : 0.0;
    }
    Steinberg::tresult PLUGIN_API setParamNormalized(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) override {
        if (id != kParamGainId) return Steinberg::kInvalidArgument;
        gain_.store(static_cast<float>(std::clamp(value, 0.0, 1.0)), std::memory_order_release);
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setComponentHandler(Steinberg::Vst::IComponentHandler*) override { return Steinberg::kResultOk; }
    Steinberg::IPlugView* PLUGIN_API createView(Steinberg::FIDString) override { return nullptr; }

private:
    std::atomic<Steinberg::uint32> refCount_{1};
    std::atomic<float> gain_{1.0f};
    std::vector<float> delayL_;
    std::vector<float> delayR_;
    size_t writeIdx_{0};
};

// ============================================================================
// 2. AtlasRefSynth — Real VST3 Virtual Instrument (MIDI IEventList -> Audio)
// ============================================================================
class AtlasRefSynth final
    : public Steinberg::Vst::IComponent,
      public Steinberg::Vst::IAudioProcessor,
      public Steinberg::Vst::IEditController {
public:
    static constexpr Steinberg::Vst::ParamID kParamLevelId = 200;

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::IPluginBase::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IComponent::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IComponent*>(this);
            return Steinberg::kResultOk;
        }
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IAudioProcessor::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IAudioProcessor*>(this);
            return Steinberg::kResultOk;
        }
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IEditController::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IEditController*>(this);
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

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown*) override {
        resetVoices();
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API terminate() override { return Steinberg::kResultOk; }

    Steinberg::tresult PLUGIN_API getControllerClassId(Steinberg::TUID) override { return Steinberg::kNotImplemented; }
    Steinberg::tresult PLUGIN_API setIoMode(Steinberg::Vst::IoMode) override { return Steinberg::kResultOk; }
    Steinberg::int32 PLUGIN_API getBusCount(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection dir) override {
        if (type == Steinberg::Vst::kAudio && dir == Steinberg::Vst::kOutput) return 1;
        if (type == Steinberg::Vst::kEvent && dir == Steinberg::Vst::kInput) return 1;
        return 0;
    }
    Steinberg::tresult PLUGIN_API getBusInfo(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection dir,
                                             Steinberg::int32 index, Steinberg::Vst::BusInfo& bus) override {
        if (index != 0) return Steinberg::kInvalidArgument;
        bus.mediaType = type;
        bus.direction = dir;
        bus.channelCount = (type == Steinberg::Vst::kAudio) ? 2 : 1;
        copyStr128(bus.name, type == Steinberg::Vst::kAudio ? "Synth Out" : "MIDI In");
        bus.busType = Steinberg::Vst::kMain;
        bus.flags = Steinberg::Vst::BusInfo::kDefaultActive;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getRoutingInfo(Steinberg::Vst::RoutingInfo&, Steinberg::Vst::RoutingInfo&) override {
        return Steinberg::kNotImplemented;
    }
    Steinberg::tresult PLUGIN_API activateBus(Steinberg::Vst::MediaType, Steinberg::Vst::BusDirection,
                                              Steinberg::int32, Steinberg::TBool) override {
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setActive(Steinberg::TBool) override {
        resetVoices();
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream* state) override {
        if (!state) return Steinberg::kInvalidArgument;
        float lvl = 0.5f;
        Steinberg::int32 r = 0;
        if (state->read(&lvl, sizeof(float), &r) == Steinberg::kResultOk && r == sizeof(float)) {
            level_.store(std::clamp(lvl, 0.0f, 1.0f), std::memory_order_release);
            return Steinberg::kResultOk;
        }
        return Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream* state) override {
        if (!state) return Steinberg::kInvalidArgument;
        float lvl = level_.load(std::memory_order_acquire);
        Steinberg::int32 w = 0;
        return state->write(&lvl, sizeof(float), &w);
    }

    Steinberg::tresult PLUGIN_API setBusArrangements(Steinberg::Vst::SpeakerArrangement*, Steinberg::int32,
                                                     Steinberg::Vst::SpeakerArrangement*, Steinberg::int32) override {
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getBusArrangement(Steinberg::Vst::BusDirection, Steinberg::int32,
                                                    Steinberg::Vst::SpeakerArrangement& arr) override {
        arr = Steinberg::Vst::SpeakerArr::kStereo;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API canProcessSampleSize(Steinberg::int32 s) override {
        return s == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue : Steinberg::kResultFalse;
    }
    Steinberg::uint32 PLUGIN_API getLatencySamples() override { return 0; }
    Steinberg::tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup& setup) override {
        sampleRate_ = setup.sampleRate > 0.0 ? setup.sampleRate : 48000.0;
        resetVoices();
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setProcessing(Steinberg::TBool state) override {
        if (!state) resetVoices();
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API process(Steinberg::Vst::ProcessData& data) override {
        if (data.numOutputs == 0 || !data.outputs || !data.outputs[0].channelBuffers32) {
            return Steinberg::kResultOk;
        }
        if (data.inputParameterChanges) {
            const Steinberg::int32 count = data.inputParameterChanges->getParameterCount();
            for (Steinberg::int32 i = 0; i < count; ++i) {
                if (auto* q = data.inputParameterChanges->getParameterData(i)) {
                    if (q->getParameterId() == kParamLevelId && q->getPointCount() > 0) {
                        Steinberg::int32 off = 0;
                        Steinberg::Vst::ParamValue val = 0.5;
                        q->getPoint(q->getPointCount() - 1, off, val);
                        level_.store(static_cast<float>(std::clamp(val, 0.0, 1.0)), std::memory_order_release);
                    }
                }
            }
        }

        const Steinberg::int32 evCount = data.inputEvents ? data.inputEvents->getEventCount() : 0;
        Steinberg::int32 evIdx = 0;
        Steinberg::Vst::Event curEv{};
        if (evCount > 0) data.inputEvents->getEvent(0, curEv);

        const float lvl = level_.load(std::memory_order_acquire);
        const Steinberg::int32 n = data.numSamples;
        float* outL = data.outputs[0].channelBuffers32[0];
        float* outR = data.outputs[0].numChannels > 1 ? data.outputs[0].channelBuffers32[1] : nullptr;
        constexpr double kTwoPi = 6.28318530717958647692;

        for (Steinberg::int32 i = 0; i < n; ++i) {
            while (evIdx < evCount && curEv.sampleOffset <= i) {
                if (curEv.type == Steinberg::Vst::Event::kNoteOnEvent && curEv.noteOn.velocity > 0.0f) {
                    trigger(curEv.noteOn.pitch, curEv.noteOn.velocity);
                } else if (curEv.type == Steinberg::Vst::Event::kNoteOffEvent ||
                           (curEv.type == Steinberg::Vst::Event::kNoteOnEvent && curEv.noteOn.velocity == 0.0f)) {
                    releaseNote(curEv.noteOn.pitch);
                }
                ++evIdx;
                if (evIdx < evCount) data.inputEvents->getEvent(evIdx, curEv);
            }

            float mix = 0.0f;
            for (auto& v : voices_) {
                if (!v.active) continue;
                mix += static_cast<float>(std::sin(v.phase)) * v.env * v.vel;
                v.phase += kTwoPi * v.freq / sampleRate_;
                if (v.phase > kTwoPi) v.phase -= kTwoPi;
                v.env *= v.released ? 0.998f : 0.9999f;
                if (v.env < 1e-5f) v.active = false;
            }
            outL[i] += mix * lvl;
            if (outR) outR[i] += mix * lvl;
        }
        return Steinberg::kResultOk;
    }
    Steinberg::uint32 PLUGIN_API getTailSamples() override { return 0; }

    Steinberg::tresult PLUGIN_API setComponentState(Steinberg::IBStream* state) override { return setState(state); }
    Steinberg::int32 PLUGIN_API getParameterCount() override { return 1; }
    Steinberg::tresult PLUGIN_API getParameterInfo(Steinberg::int32 idx, Steinberg::Vst::ParameterInfo& info) override {
        if (idx != 0) return Steinberg::kInvalidArgument;
        info = Steinberg::Vst::ParameterInfo{};
        info.id = kParamLevelId;
        copyStr128(info.title, "Level");
        copyStr128(info.shortTitle, "Lvl");
        info.defaultNormalizedValue = 0.5;
        info.flags = Steinberg::Vst::ParameterInfo::kCanAutomate;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getParamStringByValue(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue,
                                                        Steinberg::Vst::String128 s) override {
        copyStr128(s, "0.5");
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API getParamValueByString(Steinberg::Vst::ParamID, Steinberg::Vst::TChar*,
                                                        Steinberg::Vst::ParamValue& v) override {
        v = 0.5;
        return Steinberg::kResultOk;
    }
    Steinberg::Vst::ParamValue PLUGIN_API normalizedParamToPlain(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue v) override { return v; }
    Steinberg::Vst::ParamValue PLUGIN_API plainParamToNormalized(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue v) override { return v; }
    Steinberg::Vst::ParamValue PLUGIN_API getParamNormalized(Steinberg::Vst::ParamID id) override {
        return id == kParamLevelId ? static_cast<double>(level_.load(std::memory_order_acquire)) : 0.0;
    }
    Steinberg::tresult PLUGIN_API setParamNormalized(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) override {
        if (id != kParamLevelId) return Steinberg::kInvalidArgument;
        level_.store(static_cast<float>(std::clamp(value, 0.0, 1.0)), std::memory_order_release);
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setComponentHandler(Steinberg::Vst::IComponentHandler*) override { return Steinberg::kResultOk; }
    Steinberg::IPlugView* PLUGIN_API createView(Steinberg::FIDString) override { return nullptr; }

private:
    struct Voice {
        bool active{false};
        bool released{false};
        int pitch{60};
        double freq{440.0};
        double phase{0.0};
        float env{0.0f};
        float vel{0.0f};
    };
    void resetVoices() noexcept {
        for (auto& v : voices_) v = Voice{};
    }
    void trigger(int pitch, float vel) noexcept {
        Voice* t = &voices_[0];
        for (auto& v : voices_) { if (!v.active) { t = &v; break; } }
        t->active = true;
        t->released = false;
        t->pitch = pitch;
        t->freq = 440.0 * std::pow(2.0, (pitch - 69) / 12.0);
        t->phase = 0.0;
        t->env = 1.0f;
        t->vel = vel;
    }
    void releaseNote(int pitch) noexcept {
        for (auto& v : voices_) { if (v.active && v.pitch == pitch) v.released = true; }
    }

    std::atomic<Steinberg::uint32> refCount_{1};
    std::atomic<float> level_{0.5f};
    double sampleRate_{48000.0};
    std::array<Voice, 16> voices_{};
};

// ============================================================================
// IPluginFactory2 exporting both real VST3 classes
// ============================================================================
class AtlasRefPluginFactory final : public Steinberg::IPluginFactory2 {
public:
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::IPluginFactory::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::IPluginFactory2::iid)) {
            addRef();
            *obj = static_cast<Steinberg::IPluginFactory2*>(this);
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

    Steinberg::tresult PLUGIN_API getFactoryInfo(Steinberg::PFactoryInfo* info) override {
        if (!info) return Steinberg::kInvalidArgument;
        *info = Steinberg::PFactoryInfo{};
        std::strncpy(info->vendor, "JMC Studio Reference", Steinberg::PFactoryInfo::kNameSize - 1);
        std::strncpy(info->url, "https://github.com/El-Merx/jmc-studio-atlas-nextgen", Steinberg::PFactoryInfo::kURLSize - 1);
        info->flags = Steinberg::PFactoryInfo::kUnicode;
        return Steinberg::kResultOk;
    }

    Steinberg::int32 PLUGIN_API countClasses() override { return 2; }

    Steinberg::tresult PLUGIN_API getClassInfo(Steinberg::int32 index, Steinberg::PClassInfo* info) override {
        if (!info || index < 0 || index >= 2) return Steinberg::kInvalidArgument;
        *info = Steinberg::PClassInfo{};
        if (index == 0) {
            std::memcpy(info->cid, kGainDelayCid, 16);
            info->cardinality = Steinberg::PClassInfo::kManyInstances;
            std::strncpy(info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
            std::strncpy(info->name, "AtlasRefGainDelay", Steinberg::PClassInfo::kNameSize - 1);
        } else {
            std::memcpy(info->cid, kSynthCid, 16);
            info->cardinality = Steinberg::PClassInfo::kManyInstances;
            std::strncpy(info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
            std::strncpy(info->name, "AtlasRefSynth", Steinberg::PClassInfo::kNameSize - 1);
        }
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API getClassInfo2(Steinberg::int32 index, Steinberg::PClassInfo2* info) override {
        if (!info || index < 0 || index >= 2) return Steinberg::kInvalidArgument;
        *info = Steinberg::PClassInfo2{};
        if (index == 0) {
            std::memcpy(info->cid, kGainDelayCid, 16);
            info->cardinality = Steinberg::PClassInfo::kManyInstances;
            std::strncpy(info->category, kVstAudioEffectClass, sizeof(info->category) - 1);
            std::strncpy(info->name, "AtlasRefGainDelay", sizeof(info->name) - 1);
            std::strncpy(info->subCategories, "Fx|Delay", Steinberg::PClassInfo2::kSubCategoriesSize - 1);
            std::strncpy(info->vendor, "JMC Studio Reference", Steinberg::PClassInfo2::kVendorSize - 1);
            std::strncpy(info->version, "1.0.0", Steinberg::PClassInfo2::kVersionSize - 1);
        } else {
            std::memcpy(info->cid, kSynthCid, 16);
            info->cardinality = Steinberg::PClassInfo::kManyInstances;
            std::strncpy(info->category, kVstAudioEffectClass, sizeof(info->category) - 1);
            std::strncpy(info->name, "AtlasRefSynth", sizeof(info->name) - 1);
            std::strncpy(info->subCategories, "Instrument|Synth", Steinberg::PClassInfo2::kSubCategoriesSize - 1);
            std::strncpy(info->vendor, "JMC Studio Reference", Steinberg::PClassInfo2::kVendorSize - 1);
            std::strncpy(info->version, "1.0.0", Steinberg::PClassInfo2::kVersionSize - 1);
        }
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API createInstance(Steinberg::FIDString cid, Steinberg::FIDString _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(cid, kGainDelayCid)) {
            auto* inst = new AtlasRefGainDelay();
            const auto res = inst->queryInterface(_iid, obj);
            inst->release();
            return res;
        }
        if (Steinberg::FUnknownPrivate::iidEqual(cid, kSynthCid)) {
            auto* inst = new AtlasRefSynth();
            const auto res = inst->queryInterface(_iid, obj);
            inst->release();
            return res;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }

private:
    std::atomic<Steinberg::uint32> refCount_{1};
};

} // namespace

ATLAS_VST3_EXPORT Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory() {
    return new AtlasRefPluginFactory();
}

#ifdef _WIN32
ATLAS_VST3_EXPORT bool InitDll() { return true; }
ATLAS_VST3_EXPORT bool ExitDll() { return true; }
#else
ATLAS_VST3_EXPORT bool ModuleEntry(void*) { return true; }
ATLAS_VST3_EXPORT bool ModuleExit() { return true; }
#endif
