// Real Steinberg VST3 (SDK 3.8.1 MIT) Reference Plugin Module for JMC Studio ATLAS.
// Exports three genuine VST3 Audio Module Classes exercising commercial VST3 specifications:
//   1) AtlasRefGainDelay       (Fx|Delay): 128-sample PDC delay + automatable Gain (ParamID 100) + IBStream state
//   2) AtlasRefSynth           (Instrument|Synth): MIDI IEventList polyphonic synth + IMidiMapping (CC64 Sustain + PitchBend)
//   3) AtlasRefDualMasteringPro (Fx|Mastering|Dynamics): Separate IComponent + IEditController (Ozone-style dual architecture),
//      IConnectionPoint + IMessage handshake, out-of-place memset(out,0) anti-aliasing check, Sidechain Aux input bus,
//      ProcessContext tempo readout -> outputParameterChanges, and dynamic latency switch (64 -> 256 samples via kLatencyChanged).

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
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

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#ifdef _WIN32
#define ATLAS_VST3_EXPORT extern "C" __declspec(dllexport)
#else
#define ATLAS_VST3_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

// Verifies that both atlas_plugin_scanner and Vst3PluginInstance invoke InitDll / ModuleEntry
// before GetPluginFactory, as required by the Steinberg VST3 specification (CRIT-07).
std::atomic<bool> gModuleInitialized{false};

constexpr Steinberg::TUID kGainDelayCid = {
    0x41, 0x54, 0x4C, 0x53, 0x47, 0x41, 0x49, 0x4E,
    0x44, 0x45, 0x4C, 0x41, 0x59, 0x30, 0x30, 0x31
};

constexpr Steinberg::TUID kSynthCid = {
    0x41, 0x54, 0x4C, 0x53, 0x53, 0x59, 0x4E, 0x54,
    0x48, 0x56, 0x53, 0x54, 0x33, 0x30, 0x30, 0x32
};

// "ATLSDUALMSTR0003" -> hex 41544C534455414C4D53545230303033
constexpr Steinberg::TUID kDualMasteringCid = {
    0x41, 0x54, 0x4C, 0x53, 0x44, 0x55, 0x41, 0x4C,
    0x4D, 0x53, 0x54, 0x52, 0x30, 0x30, 0x30, 0x33
};

// Separate EditController class ID for AtlasRefDualMasteringPro
constexpr Steinberg::TUID kDualMasteringCtrlCid = {
    0x41, 0x54, 0x4C, 0x53, 0x44, 0x55, 0x41, 0x4C,
    0x43, 0x54, 0x52, 0x4C, 0x30, 0x30, 0x30, 0x34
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
        delayL_.assign(kLatency + 1, 0.0f);
        delayR_.assign(kLatency + 1, 0.0f);
        writeIdx_ = 0;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API terminate() override { return Steinberg::kResultOk; }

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
    Steinberg::tresult PLUGIN_API getParamStringByValue(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue val,
                                                        Steinberg::Vst::String128 s) override {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(val));
        copyStr128(s, buf);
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
// 2. AtlasRefSynth — Real VST3 Virtual Instrument (MIDI IEventList + IMidiMapping CC64/PitchBend)
// ============================================================================
class AtlasRefSynth final
    : public Steinberg::Vst::IComponent,
      public Steinberg::Vst::IAudioProcessor,
      public Steinberg::Vst::IEditController,
      public Steinberg::Vst::IMidiMapping {
public:
    static constexpr Steinberg::Vst::ParamID kParamLevelId = 200;
    static constexpr Steinberg::Vst::ParamID kParamSustainId = 201;
    static constexpr Steinberg::Vst::ParamID kParamPitchBendId = 202;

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
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IMidiMapping::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IMidiMapping*>(this);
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
                    if (q->getPointCount() <= 0) continue;
                    Steinberg::int32 off = 0;
                    Steinberg::Vst::ParamValue val = 0.5;
                    q->getPoint(q->getPointCount() - 1, off, val);
                    if (q->getParameterId() == kParamLevelId) {
                        level_.store(static_cast<float>(std::clamp(val, 0.0, 1.0)), std::memory_order_release);
                    } else if (q->getParameterId() == kParamSustainId) {
                        const bool pedalOn = (val >= 0.5);
                        const bool wasOn = sustainPedal_.exchange(pedalOn, std::memory_order_acq_rel);
                        if (wasOn && !pedalOn) {
                            for (auto& v : voices_) {
                                if (v.active && v.sustained) {
                                    v.sustained = false;
                                    v.released = true;
                                }
                            }
                        }
                    } else if (q->getParameterId() == kParamPitchBendId) {
                        pitchBendNorm_.store(static_cast<float>(std::clamp(val, 0.0, 1.0)), std::memory_order_release);
                    }
                }
            }
        }

        const Steinberg::int32 evCount = data.inputEvents ? data.inputEvents->getEventCount() : 0;
        Steinberg::int32 evIdx = 0;
        Steinberg::Vst::Event curEv{};
        if (evCount > 0) data.inputEvents->getEvent(0, curEv);

        const float lvl = level_.load(std::memory_order_acquire);
        const bool pedal = sustainPedal_.load(std::memory_order_acquire);
        const double bendRatio = std::pow(2.0, ((static_cast<double>(pitchBendNorm_.load(std::memory_order_acquire)) - 0.5) * 4.0) / 12.0);
        const Steinberg::int32 n = data.numSamples;
        float* outL = data.outputs[0].channelBuffers32[0];
        float* outR = data.outputs[0].numChannels > 1 ? data.outputs[0].channelBuffers32[1] : nullptr;
        constexpr double kTwoPi = 6.28318530717958647692;

        std::memset(outL, 0, static_cast<size_t>(n) * sizeof(float));
        if (outR) std::memset(outR, 0, static_cast<size_t>(n) * sizeof(float));

        for (Steinberg::int32 i = 0; i < n; ++i) {
            while (evIdx < evCount && curEv.sampleOffset <= i) {
                if (curEv.type == Steinberg::Vst::Event::kNoteOnEvent && curEv.noteOn.velocity > 0.0f) {
                    trigger(curEv.noteOn.pitch, curEv.noteOn.velocity);
                } else if (curEv.type == Steinberg::Vst::Event::kNoteOffEvent ||
                           (curEv.type == Steinberg::Vst::Event::kNoteOnEvent && curEv.noteOn.velocity == 0.0f)) {
                    releaseNote(curEv.noteOn.pitch, pedal);
                }
                ++evIdx;
                if (evIdx < evCount) data.inputEvents->getEvent(evIdx, curEv);
            }

            float mix = 0.0f;
            for (auto& v : voices_) {
                if (!v.active) continue;
                mix += static_cast<float>(std::sin(v.phase)) * v.env * v.vel;
                v.phase += kTwoPi * (v.freq * bendRatio) / sampleRate_;
                if (v.phase > kTwoPi) v.phase -= kTwoPi;
                if (!v.sustained) {
                    v.env *= v.released ? 0.992f : 0.9999f;
                }
                if (v.env < 1e-5f) v.active = false;
            }
            outL[i] += mix * lvl;
            if (outR) outR[i] += mix * lvl;
        }
        return Steinberg::kResultOk;
    }
    Steinberg::uint32 PLUGIN_API getTailSamples() override { return 0; }

    Steinberg::tresult PLUGIN_API setComponentState(Steinberg::IBStream* state) override { return setState(state); }
    Steinberg::int32 PLUGIN_API getParameterCount() override { return 3; }
    Steinberg::tresult PLUGIN_API getParameterInfo(Steinberg::int32 idx, Steinberg::Vst::ParameterInfo& info) override {
        info = Steinberg::Vst::ParameterInfo{};
        info.flags = Steinberg::Vst::ParameterInfo::kCanAutomate;
        if (idx == 0) {
            info.id = kParamLevelId;
            copyStr128(info.title, "Level");
            copyStr128(info.shortTitle, "Lvl");
            info.defaultNormalizedValue = 0.5;
            return Steinberg::kResultOk;
        }
        if (idx == 1) {
            info.id = kParamSustainId;
            copyStr128(info.title, "Sustain Pedal");
            copyStr128(info.shortTitle, "Sust");
            info.stepCount = 1;
            info.defaultNormalizedValue = 0.0;
            return Steinberg::kResultOk;
        }
        if (idx == 2) {
            info.id = kParamPitchBendId;
            copyStr128(info.title, "Pitch Bend");
            copyStr128(info.shortTitle, "Bend");
            copyStr128(info.units, "st");
            info.defaultNormalizedValue = 0.5;
            return Steinberg::kResultOk;
        }
        return Steinberg::kInvalidArgument;
    }
    Steinberg::tresult PLUGIN_API getParamStringByValue(Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue val,
                                                        Steinberg::Vst::String128 s) override {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(val));
        copyStr128(s, buf);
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
        if (id == kParamLevelId) return static_cast<double>(level_.load(std::memory_order_acquire));
        if (id == kParamSustainId) return sustainPedal_.load(std::memory_order_acquire) ? 1.0 : 0.0;
        if (id == kParamPitchBendId) return static_cast<double>(pitchBendNorm_.load(std::memory_order_acquire));
        return 0.0;
    }
    Steinberg::tresult PLUGIN_API setParamNormalized(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) override {
        const float c = static_cast<float>(std::clamp(value, 0.0, 1.0));
        if (id == kParamLevelId) { level_.store(c, std::memory_order_release); return Steinberg::kResultOk; }
        if (id == kParamSustainId) { sustainPedal_.store(c >= 0.5f, std::memory_order_release); return Steinberg::kResultOk; }
        if (id == kParamPitchBendId) { pitchBendNorm_.store(c, std::memory_order_release); return Steinberg::kResultOk; }
        return Steinberg::kInvalidArgument;
    }
    Steinberg::tresult PLUGIN_API setComponentHandler(Steinberg::Vst::IComponentHandler*) override { return Steinberg::kResultOk; }
    Steinberg::IPlugView* PLUGIN_API createView(Steinberg::FIDString) override { return nullptr; }

    // IMidiMapping (maps CC64 Sustain -> 201 and PitchBend -> 202 across all 16 MIDI channels)
    Steinberg::tresult PLUGIN_API getMidiControllerAssignment(Steinberg::int32 busIndex,
                                                              Steinberg::int16 channel,
                                                              Steinberg::Vst::CtrlNumber ctrl,
                                                              Steinberg::Vst::ParamID& id) override {
        if (busIndex != 0 || channel < 0 || channel >= 16) return Steinberg::kResultFalse;
        if (ctrl == Steinberg::Vst::kCtrlSustainOnOff) {
            id = kParamSustainId;
            return Steinberg::kResultOk;
        }
        if (ctrl == Steinberg::Vst::kPitchBend) {
            id = kParamPitchBendId;
            return Steinberg::kResultOk;
        }
        return Steinberg::kResultFalse;
    }

private:
    struct Voice {
        bool active{false};
        bool released{false};
        bool sustained{false};
        int pitch{60};
        double freq{440.0};
        double phase{0.0};
        float env{0.0f};
        float vel{0.0f};
    };
    void resetVoices() noexcept {
        for (auto& v : voices_) v = Voice{};
        sustainPedal_.store(false, std::memory_order_release);
        pitchBendNorm_.store(0.5f, std::memory_order_release);
    }
    void trigger(int pitch, float vel) noexcept {
        Voice* t = &voices_[0];
        for (auto& v : voices_) { if (!v.active) { t = &v; break; } }
        t->active = true;
        t->released = false;
        t->sustained = false;
        t->pitch = pitch;
        t->freq = 440.0 * std::pow(2.0, (pitch - 69) / 12.0);
        t->phase = 0.0;
        t->env = 1.0f;
        t->vel = vel;
    }
    void releaseNote(int pitch, bool pedalDown) noexcept {
        for (auto& v : voices_) {
            if (v.active && v.pitch == pitch) {
                if (pedalDown) v.sustained = true;
                else v.released = true;
            }
        }
    }

    std::atomic<Steinberg::uint32> refCount_{1};
    std::atomic<float> level_{0.5f};
    std::atomic<bool> sustainPedal_{false};
    std::atomic<float> pitchBendNorm_{0.5f};
    double sampleRate_{48000.0};
    std::array<Voice, 16> voices_{};
};

// ============================================================================
// 3. AtlasRefDualMasteringPro — Commercial Dual-Component VST3 (Ozone/MANTRA architecture)
//    Separate Processor (IComponent+IAudioProcessor+IConnectionPoint) and
//    Controller (IEditController+IConnectionPoint) communicating via IMessage.
// ============================================================================
struct DualMasteringParamIds {
    static constexpr Steinberg::Vst::ParamID kGain = 1001;
    static constexpr Steinberg::Vst::ParamID kMix = 1002;
    static constexpr Steinberg::Vst::ParamID kTempoProbe = 1003; // DSP -> Controller output param
    static constexpr Steinberg::Vst::ParamID kHandshakeProbe = 1004; // 1.0 once IConnectionPoint IMessage succeeded
    static constexpr Steinberg::Vst::ParamID kLinearPhase = 1005; // 0 = 64 samples PDC, 1 = 256 samples PDC
};

class AtlasRefDualMasteringComponent final
    : public Steinberg::Vst::IComponent,
      public Steinberg::Vst::IAudioProcessor,
      public Steinberg::Vst::IConnectionPoint {
public:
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
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IConnectionPoint::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IConnectionPoint*>(this);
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

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown* context) override {
        if (context) {
            context->queryInterface(Steinberg::Vst::IHostApplication::iid, reinterpret_cast<void**>(&hostApp_));
        }
        delayL_.assign(512, 0.0f);
        delayR_.assign(512, 0.0f);
        writeIdx_ = 0;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API terminate() override {
        if (hostApp_) { hostApp_->release(); hostApp_ = nullptr; }
        peer_ = nullptr;
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API getControllerClassId(Steinberg::TUID classId) override {
        std::memcpy(classId, kDualMasteringCtrlCid, sizeof(Steinberg::TUID));
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setIoMode(Steinberg::Vst::IoMode) override { return Steinberg::kResultOk; }
    Steinberg::int32 PLUGIN_API getBusCount(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection dir) override {
        if (type != Steinberg::Vst::kAudio) return 0;
        // Main stereo input + auxiliary Sidechain input (verifies multi-bus provisioning in host!)
        return (dir == Steinberg::Vst::kInput) ? 2 : 1;
    }
    Steinberg::tresult PLUGIN_API getBusInfo(Steinberg::Vst::MediaType type, Steinberg::Vst::BusDirection dir,
                                             Steinberg::int32 index, Steinberg::Vst::BusInfo& bus) override {
        if (type != Steinberg::Vst::kAudio) return Steinberg::kInvalidArgument;
        if (dir == Steinberg::Vst::kInput && (index < 0 || index > 1)) return Steinberg::kInvalidArgument;
        if (dir == Steinberg::Vst::kOutput && index != 0) return Steinberg::kInvalidArgument;
        bus.mediaType = type;
        bus.direction = dir;
        bus.channelCount = 2;
        if (dir == Steinberg::Vst::kInput && index == 1) {
            copyStr128(bus.name, "Sidechain In");
            bus.busType = Steinberg::Vst::kAux;
            bus.flags = 0;
        } else {
            copyStr128(bus.name, dir == Steinberg::Vst::kInput ? "Main In" : "Main Out");
            bus.busType = Steinberg::Vst::kMain;
            bus.flags = Steinberg::Vst::BusInfo::kDefaultActive;
        }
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
        float vals[3]{0.5f, 1.0f, 0.0f};
        Steinberg::int32 rd = 0;
        if (state->read(vals, sizeof(vals), &rd) == Steinberg::kResultOk && rd == sizeof(vals)) {
            gainNorm_.store(std::clamp(vals[0], 0.0f, 1.0f), std::memory_order_release);
            mixNorm_.store(std::clamp(vals[1], 0.0f, 1.0f), std::memory_order_release);
            linearPhase_.store(vals[2] >= 0.5f, std::memory_order_release);
            return Steinberg::kResultOk;
        }
        return Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream* state) override {
        if (!state) return Steinberg::kInvalidArgument;
        float vals[3]{
            gainNorm_.load(std::memory_order_acquire),
            mixNorm_.load(std::memory_order_acquire),
            linearPhase_.load(std::memory_order_acquire) ? 1.0f : 0.0f
        };
        Steinberg::int32 wr = 0;
        return state->write(vals, sizeof(vals), &wr);
    }

    // IConnectionPoint
    Steinberg::tresult PLUGIN_API connect(Steinberg::Vst::IConnectionPoint* other) override {
        if (!other) return Steinberg::kInvalidArgument;
        peer_ = other;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API disconnect(Steinberg::Vst::IConnectionPoint*) override {
        peer_ = nullptr;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage* message) override {
        if (!message) return Steinberg::kInvalidArgument;
        const char* id = message->getMessageID();
        if (id && std::strcmp(id, "Handshake") == 0 && message->getAttributes()) {
            Steinberg::int64 magic = 0;
            if (message->getAttributes()->getInt("Magic", magic) == Steinberg::kResultOk && magic == 777) {
                handshakeOk_.store(true, std::memory_order_release);
                if (peer_ && hostApp_) {
                    Steinberg::Vst::IMessage* ack = nullptr;
                    Steinberg::TUID msgIid;
                    std::memcpy(msgIid, Steinberg::Vst::IMessage::iid, sizeof(Steinberg::TUID));
                    if (hostApp_->createInstance(msgIid, msgIid, reinterpret_cast<void**>(&ack)) == Steinberg::kResultOk && ack) {
                        ack->setMessageID("HandshakeAck");
                        if (ack->getAttributes()) ack->getAttributes()->setInt("Ready", 1);
                        peer_->notify(ack);
                        ack->release();
                    }
                }
            }
        } else if (id && std::strcmp(id, "LinearPhaseMode") == 0 && message->getAttributes()) {
            Steinberg::int64 on = 0;
            if (message->getAttributes()->getInt("Enabled", on) == Steinberg::kResultOk) {
                linearPhase_.store(on != 0, std::memory_order_release);
            }
        }
        return Steinberg::kResultOk;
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
    Steinberg::tresult PLUGIN_API canProcessSampleSize(Steinberg::int32 s) override {
        return s == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue : Steinberg::kResultFalse;
    }
    Steinberg::uint32 PLUGIN_API getLatencySamples() override {
        return linearPhase_.load(std::memory_order_acquire) ? 256u : 64u;
    }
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
                    if (q->getPointCount() <= 0) continue;
                    Steinberg::int32 off = 0;
                    Steinberg::Vst::ParamValue val = 0.0;
                    q->getPoint(q->getPointCount() - 1, off, val);
                    if (q->getParameterId() == DualMasteringParamIds::kGain) {
                        gainNorm_.store(static_cast<float>(std::clamp(val, 0.0, 1.0)), std::memory_order_release);
                    } else if (q->getParameterId() == DualMasteringParamIds::kMix) {
                        mixNorm_.store(static_cast<float>(std::clamp(val, 0.0, 1.0)), std::memory_order_release);
                    } else if (q->getParameterId() == DualMasteringParamIds::kLinearPhase) {
                        linearPhase_.store(val >= 0.5, std::memory_order_release);
                    }
                }
            }
        }

        // Report ProcessContext tempo back to Controller via outputParameterChanges (verifies ProcessContext!)
        if (data.processContext &&
            (data.processContext->state & Steinberg::Vst::ProcessContext::kTempoValid) != 0 &&
            data.outputParameterChanges) {
            const double normTempo = std::clamp(data.processContext->tempo / 300.0, 0.0, 1.0);
            Steinberg::int32 qIdx = 0;
            if (auto* oq = data.outputParameterChanges->addParameterData(DualMasteringParamIds::kTempoProbe, qIdx)) {
                Steinberg::int32 ptIdx = 0;
                oq->addPoint(0, normTempo, ptIdx);
            }
        }

        if (data.numOutputs == 0 || !data.outputs || !data.outputs[0].channelBuffers32 ||
            data.numInputs < 2 || !data.inputs || !data.inputs[0].channelBuffers32 || !data.inputs[1].channelBuffers32) {
            return Steinberg::kResultOk;
        }

        const Steinberg::int32 n = data.numSamples;
        const float* inL = data.inputs[0].channelBuffers32[0];
        const float* inR = data.inputs[0].numChannels > 1 ? data.inputs[0].channelBuffers32[1] : inL;
        const float* scL = data.inputs[1].channelBuffers32[0]; // Verify sidechain bus pointer is valid!
        float* outL = data.outputs[0].channelBuffers32[0];
        float* outR = data.outputs[0].numChannels > 1 ? data.outputs[0].channelBuffers32[1] : nullptr;

        // Deliberate memset(out, 0) BEFORE reading inL/inR: fails immediately if host aliases inputs == outputs!
        std::memset(outL, 0, static_cast<size_t>(n) * sizeof(float));
        if (outR) std::memset(outR, 0, static_cast<size_t>(n) * sizeof(float));

        const uint32_t lat = getLatencySamples();
        const float gain = gainNorm_.load(std::memory_order_acquire) * 2.0f; // 0.5 -> 1.0x
        const float mix = mixNorm_.load(std::memory_order_acquire);
        const size_t cap = delayL_.size();

        for (Steinberg::int32 i = 0; i < n; ++i) {
            const size_t readIdx = (writeIdx_ + cap - lat) % cap;
            const float dryL = delayL_[readIdx];
            const float dryR = delayR_[readIdx];
            delayL_[writeIdx_] = inL[i] + scL[i] * 0.0f;
            delayR_[writeIdx_] = inR[i];
            outL[i] = dryL * (1.0f - mix) + (dryL * gain) * mix;
            if (outR) outR[i] = dryR * (1.0f - mix) + (dryR * gain) * mix;
            writeIdx_ = (writeIdx_ + 1) % cap;
        }
        return Steinberg::kResultOk;
    }
    Steinberg::uint32 PLUGIN_API getTailSamples() override { return getLatencySamples(); }

private:
    std::atomic<Steinberg::uint32> refCount_{1};
    Steinberg::Vst::IHostApplication* hostApp_{nullptr};
    Steinberg::Vst::IConnectionPoint* peer_{nullptr};
    std::atomic<bool> handshakeOk_{false};
    std::atomic<float> gainNorm_{0.5f};
    std::atomic<float> mixNorm_{1.0f};
    std::atomic<bool> linearPhase_{false};
    std::vector<float> delayL_;
    std::vector<float> delayR_;
    size_t writeIdx_{0};
};

class AtlasRefDualMasteringController final
    : public Steinberg::Vst::IEditController,
      public Steinberg::Vst::IConnectionPoint {
public:
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID _iid, void** obj) override {
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::IPluginBase::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IEditController::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IEditController*>(this);
            return Steinberg::kResultOk;
        }
        if (Steinberg::FUnknownPrivate::iidEqual(_iid, Steinberg::Vst::IConnectionPoint::iid)) {
            addRef();
            *obj = static_cast<Steinberg::Vst::IConnectionPoint*>(this);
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

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown* context) override {
        if (context) {
            context->queryInterface(Steinberg::Vst::IHostApplication::iid, reinterpret_cast<void**>(&hostApp_));
        }
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API terminate() override {
        if (hostApp_) { hostApp_->release(); hostApp_ = nullptr; }
        handler_ = nullptr;
        peer_ = nullptr;
        return Steinberg::kResultOk;
    }

    // IConnectionPoint
    Steinberg::tresult PLUGIN_API connect(Steinberg::Vst::IConnectionPoint* other) override {
        if (!other) return Steinberg::kInvalidArgument;
        peer_ = other;
        if (hostApp_) {
            Steinberg::Vst::IMessage* msg = nullptr;
            Steinberg::TUID msgIid;
            std::memcpy(msgIid, Steinberg::Vst::IMessage::iid, sizeof(Steinberg::TUID));
            if (hostApp_->createInstance(msgIid, msgIid, reinterpret_cast<void**>(&msg)) == Steinberg::kResultOk && msg) {
                msg->setMessageID("Handshake");
                if (msg->getAttributes()) msg->getAttributes()->setInt("Magic", 777);
                peer_->notify(msg);
                msg->release();
            }
        }
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API disconnect(Steinberg::Vst::IConnectionPoint*) override {
        peer_ = nullptr;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage* message) override {
        if (!message) return Steinberg::kInvalidArgument;
        const char* id = message->getMessageID();
        if (id && std::strcmp(id, "HandshakeAck") == 0 && message->getAttributes()) {
            Steinberg::int64 ready = 0;
            if (message->getAttributes()->getInt("Ready", ready) == Steinberg::kResultOk && ready == 1) {
                handshakeAck_.store(true, std::memory_order_release);
            }
        }
        return Steinberg::kResultOk;
    }

    // IEditController
    Steinberg::tresult PLUGIN_API setComponentState(Steinberg::IBStream* state) override {
        if (!state) return Steinberg::kInvalidArgument;
        float vals[3]{0.5f, 1.0f, 0.0f};
        Steinberg::int32 rd = 0;
        if (state->read(vals, sizeof(vals), &rd) == Steinberg::kResultOk && rd == sizeof(vals)) {
            gain_ = vals[0];
            mix_ = vals[1];
            linearPhase_ = vals[2] >= 0.5f ? 1.0 : 0.0;
            return Steinberg::kResultOk;
        }
        return Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API setState(Steinberg::IBStream*) override { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API getState(Steinberg::IBStream*) override { return Steinberg::kResultOk; }

    Steinberg::int32 PLUGIN_API getParameterCount() override { return 5; }
    Steinberg::tresult PLUGIN_API getParameterInfo(Steinberg::int32 idx, Steinberg::Vst::ParameterInfo& info) override {
        info = Steinberg::Vst::ParameterInfo{};
        if (idx == 0) {
            info.id = DualMasteringParamIds::kGain;
            copyStr128(info.title, "Output Gain");
            copyStr128(info.shortTitle, "Gain");
            copyStr128(info.units, "x");
            info.defaultNormalizedValue = 0.5;
            info.flags = Steinberg::Vst::ParameterInfo::kCanAutomate;
            return Steinberg::kResultOk;
        }
        if (idx == 1) {
            info.id = DualMasteringParamIds::kMix;
            copyStr128(info.title, "Dry/Wet Mix");
            copyStr128(info.shortTitle, "Mix");
            copyStr128(info.units, "%");
            info.defaultNormalizedValue = 1.0;
            info.flags = Steinberg::Vst::ParameterInfo::kCanAutomate;
            return Steinberg::kResultOk;
        }
        if (idx == 2) {
            info.id = DualMasteringParamIds::kTempoProbe;
            copyStr128(info.title, "Detected Tempo");
            copyStr128(info.shortTitle, "BPM");
            copyStr128(info.units, "BPM");
            info.defaultNormalizedValue = 0.4;
            info.flags = Steinberg::Vst::ParameterInfo::kIsReadOnly;
            return Steinberg::kResultOk;
        }
        if (idx == 3) {
            info.id = DualMasteringParamIds::kHandshakeProbe;
            copyStr128(info.title, "IPC Connected");
            copyStr128(info.shortTitle, "IPC");
            info.defaultNormalizedValue = 0.0;
            info.flags = Steinberg::Vst::ParameterInfo::kIsReadOnly;
            return Steinberg::kResultOk;
        }
        if (idx == 4) {
            info.id = DualMasteringParamIds::kLinearPhase;
            copyStr128(info.title, "Linear Phase IRC");
            copyStr128(info.shortTitle, "LinPh");
            info.stepCount = 1;
            info.defaultNormalizedValue = 0.0;
            info.flags = Steinberg::Vst::ParameterInfo::kCanAutomate;
            return Steinberg::kResultOk;
        }
        return Steinberg::kInvalidArgument;
    }
    Steinberg::tresult PLUGIN_API getParamStringByValue(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue val,
                                                        Steinberg::Vst::String128 s) override {
        char buf[32]{};
        if (id == DualMasteringParamIds::kGain) std::snprintf(buf, sizeof(buf), "%.2fx", val * 2.0);
        else if (id == DualMasteringParamIds::kMix) std::snprintf(buf, sizeof(buf), "%.0f%%", val * 100.0);
        else if (id == DualMasteringParamIds::kTempoProbe) std::snprintf(buf, sizeof(buf), "%.1f", val * 300.0);
        else if (id == DualMasteringParamIds::kLinearPhase) std::snprintf(buf, sizeof(buf), "%s", val >= 0.5 ? "Linear (256)" : "MinPhase (64)");
        else std::snprintf(buf, sizeof(buf), "%.2f", val);
        copyStr128(s, buf);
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
        if (id == DualMasteringParamIds::kGain) return gain_;
        if (id == DualMasteringParamIds::kMix) return mix_;
        if (id == DualMasteringParamIds::kTempoProbe) return tempoProbe_;
        if (id == DualMasteringParamIds::kHandshakeProbe) return handshakeAck_.load(std::memory_order_acquire) ? 1.0 : 0.0;
        if (id == DualMasteringParamIds::kLinearPhase) return linearPhase_;
        return 0.0;
    }
    Steinberg::tresult PLUGIN_API setParamNormalized(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value) override {
        const double c = std::clamp(value, 0.0, 1.0);
        if (id == DualMasteringParamIds::kGain) { gain_ = c; return Steinberg::kResultOk; }
        if (id == DualMasteringParamIds::kMix) { mix_ = c; return Steinberg::kResultOk; }
        if (id == DualMasteringParamIds::kTempoProbe) { tempoProbe_ = c; return Steinberg::kResultOk; }
        if (id == DualMasteringParamIds::kLinearPhase) {
            const bool wasLin = (linearPhase_ >= 0.5);
            const bool nowLin = (c >= 0.5);
            linearPhase_ = nowLin ? 1.0 : 0.0;
            if (wasLin != nowLin) {
                if (peer_ && hostApp_) {
                    Steinberg::Vst::IMessage* msg = nullptr;
                    Steinberg::TUID msgIid;
                    std::memcpy(msgIid, Steinberg::Vst::IMessage::iid, sizeof(Steinberg::TUID));
                    if (hostApp_->createInstance(msgIid, msgIid, reinterpret_cast<void**>(&msg)) == Steinberg::kResultOk && msg) {
                        msg->setMessageID("LinearPhaseMode");
                        if (msg->getAttributes()) msg->getAttributes()->setInt("Enabled", nowLin ? 1 : 0);
                        peer_->notify(msg);
                        msg->release();
                    }
                }
                if (handler_) {
                    handler_->beginEdit(id);
                    handler_->performEdit(id, linearPhase_);
                    handler_->endEdit(id);
                    handler_->restartComponent(Steinberg::Vst::kLatencyChanged);
                }
            }
            return Steinberg::kResultOk;
        }
        return Steinberg::kInvalidArgument;
    }
    Steinberg::tresult PLUGIN_API setComponentHandler(Steinberg::Vst::IComponentHandler* handler) override {
        handler_ = handler;
        return Steinberg::kResultOk;
    }
    Steinberg::IPlugView* PLUGIN_API createView(Steinberg::FIDString) override { return nullptr; }

private:
    std::atomic<Steinberg::uint32> refCount_{1};
    Steinberg::Vst::IHostApplication* hostApp_{nullptr};
    Steinberg::Vst::IComponentHandler* handler_{nullptr};
    Steinberg::Vst::IConnectionPoint* peer_{nullptr};
    std::atomic<bool> handshakeAck_{false};
    double gain_{0.5};
    double mix_{1.0};
    double tempoProbe_{0.4};
    double linearPhase_{0.0};
};

// ============================================================================
// IPluginFactory2 exporting all 4 VST3 classes (3 Audio Effects/Instruments + 1 Separate Controller)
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

    Steinberg::int32 PLUGIN_API countClasses() override { return 4; }

    Steinberg::tresult PLUGIN_API getClassInfo(Steinberg::int32 index, Steinberg::PClassInfo* info) override {
        if (!info || index < 0 || index >= 4) return Steinberg::kInvalidArgument;
        *info = Steinberg::PClassInfo{};
        info->cardinality = Steinberg::PClassInfo::kManyInstances;
        if (index == 0) {
            std::memcpy(info->cid, kGainDelayCid, 16);
            std::strncpy(info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
            std::strncpy(info->name, "AtlasRefGainDelay", Steinberg::PClassInfo::kNameSize - 1);
        } else if (index == 1) {
            std::memcpy(info->cid, kSynthCid, 16);
            std::strncpy(info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
            std::strncpy(info->name, "AtlasRefSynth", Steinberg::PClassInfo::kNameSize - 1);
        } else if (index == 2) {
            std::memcpy(info->cid, kDualMasteringCid, 16);
            std::strncpy(info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
            std::strncpy(info->name, "AtlasRefDualMasteringPro", Steinberg::PClassInfo::kNameSize - 1);
        } else {
            std::memcpy(info->cid, kDualMasteringCtrlCid, 16);
            std::strncpy(info->category, kVstComponentControllerClass, Steinberg::PClassInfo::kCategorySize - 1);
            std::strncpy(info->name, "AtlasRefDualMasteringController", Steinberg::PClassInfo::kNameSize - 1);
        }
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API getClassInfo2(Steinberg::int32 index, Steinberg::PClassInfo2* info) override {
        if (!info || index < 0 || index >= 4) return Steinberg::kInvalidArgument;
        *info = Steinberg::PClassInfo2{};
        info->cardinality = Steinberg::PClassInfo::kManyInstances;
        std::strncpy(info->vendor, "JMC Studio Reference", Steinberg::PClassInfo2::kVendorSize - 1);
        std::strncpy(info->version, "2.0.0", Steinberg::PClassInfo2::kVersionSize - 1);
        if (index == 0) {
            std::memcpy(info->cid, kGainDelayCid, 16);
            std::strncpy(info->category, kVstAudioEffectClass, sizeof(info->category) - 1);
            std::strncpy(info->name, "AtlasRefGainDelay", sizeof(info->name) - 1);
            std::strncpy(info->subCategories, "Fx|Delay", Steinberg::PClassInfo2::kSubCategoriesSize - 1);
        } else if (index == 1) {
            std::memcpy(info->cid, kSynthCid, 16);
            std::strncpy(info->category, kVstAudioEffectClass, sizeof(info->category) - 1);
            std::strncpy(info->name, "AtlasRefSynth", sizeof(info->name) - 1);
            std::strncpy(info->subCategories, "Instrument|Synth", Steinberg::PClassInfo2::kSubCategoriesSize - 1);
        } else if (index == 2) {
            std::memcpy(info->cid, kDualMasteringCid, 16);
            std::strncpy(info->category, kVstAudioEffectClass, sizeof(info->category) - 1);
            std::strncpy(info->name, "AtlasRefDualMasteringPro", sizeof(info->name) - 1);
            std::strncpy(info->subCategories, "Fx|Mastering|Dynamics", Steinberg::PClassInfo2::kSubCategoriesSize - 1);
        } else {
            std::memcpy(info->cid, kDualMasteringCtrlCid, 16);
            std::strncpy(info->category, kVstComponentControllerClass, sizeof(info->category) - 1);
            std::strncpy(info->name, "AtlasRefDualMasteringController", sizeof(info->name) - 1);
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
        if (Steinberg::FUnknownPrivate::iidEqual(cid, kDualMasteringCid)) {
            auto* inst = new AtlasRefDualMasteringComponent();
            const auto res = inst->queryInterface(_iid, obj);
            inst->release();
            return res;
        }
        if (Steinberg::FUnknownPrivate::iidEqual(cid, kDualMasteringCtrlCid)) {
            auto* inst = new AtlasRefDualMasteringController();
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
    if (!gModuleInitialized.load(std::memory_order_acquire)) {
        return nullptr;
    }
    return new AtlasRefPluginFactory();
}

#ifdef _WIN32
ATLAS_VST3_EXPORT bool InitDll() {
    gModuleInitialized.store(true, std::memory_order_release);
    return true;
}
ATLAS_VST3_EXPORT bool ExitDll() {
    gModuleInitialized.store(false, std::memory_order_release);
    return true;
}
#else
ATLAS_VST3_EXPORT bool ModuleEntry(void*) {
    gModuleInitialized.store(true, std::memory_order_release);
    return true;
}
ATLAS_VST3_EXPORT bool ModuleExit() {
    gModuleInitialized.store(false, std::memory_order_release);
    return true;
}
#endif
