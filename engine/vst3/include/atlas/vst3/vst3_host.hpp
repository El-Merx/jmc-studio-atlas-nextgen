#pragma once

#include "atlas/dsp/processor.hpp"
#include "atlas/vst3/plugin_registry.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace atlas::vst3 {

struct Vst3ParameterInfo {
    uint32_t id{0};
    std::string title;
    std::string units;
    double defaultNormalized{0.0};
    int32_t stepCount{0};
    bool canAutomate{false};
    bool isReadOnly{false};
};

/// Real Steinberg VST3 (SDK 3.8.1 MIT) Commercial-Grade Plugin Instance Host.
/// Implements:
///   - InitDll / ModuleEntry & ExitDll / ModuleExit lifecycle
///   - Single-component and dual-component (IComponent + separate IEditController) architectures
///   - Bidirectional IConnectionPoint + IHostApplication IMessage / IAttributeList factory
///   - IComponentHandler & IComponentHandler2 (performEdit -> 256-slot SPSC queue, kLatencyChanged -> dynamic PDC)
///   - Populated Steinberg::Vst::ProcessContext (tempo, meter, musical position, sample clock, transport state)
///   - Non-aliasing separate input/output audio buffers + silent sidechain/auxiliary bus provisioning
///   - IMidiMapping translation of MIDI CC (CC1/CC4/CC11/CC64/etc.) and Pitch Bend to sample-accurate automation
///   - IPlugFrame dynamic view resizing + safe editor lifecycle (closeEditor before HWND/X11 teardown)
class Vst3PluginInstance final : public dsp::IAudioProcessor {
public:
    Vst3PluginInstance();
    ~Vst3PluginInstance() override;

    Vst3PluginInstance(const Vst3PluginInstance&) = delete;
    Vst3PluginInstance& operator=(const Vst3PluginInstance&) = delete;

    /// Loads a .vst3 bundle (Windows x64 or Linux x64) and instantiates the specified class UID
    /// (or the first Audio Module Class if `classUidHex` is empty).
    bool load(const std::string& bundlePath, const std::string& classUidHex = "");
    void unload();

    [[nodiscard]] bool isLoaded() const noexcept;
    [[nodiscard]] std::string lastError() const;
    [[nodiscard]] std::string bundlePath() const;
    [[nodiscard]] std::string classUidHex() const;
    [[nodiscard]] std::vector<Vst3ParameterInfo> parameters() const;
    [[nodiscard]] uint32_t parameterIdAt(uint32_t index) const noexcept;
    [[nodiscard]] std::string formatParameterValue(uint32_t paramId, double normalizedValue) const;

    /// Native editor GUI hosting (Windows HWND / Linux X11) with IPlugFrame support.
    bool openEditor(void* nativeParentHandle);
    void closeEditor();
    [[nodiscard]] bool hasEditor() const noexcept;
    bool getEditorSize(uint32_t& outWidth, uint32_t& outHeight) const;
    void setEditorResizeCallback(std::function<void(uint32_t, uint32_t)> cb);

    /// Drains DSP->Controller output parameter changes on the UI thread (for plugin meters/analyzers).
    void pollUiCallbacks() noexcept;

    // IAudioProcessor interface
    [[nodiscard]] std::string_view name() const noexcept override;
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) override;
    void reset() noexcept override;
    [[nodiscard]] uint32_t getLatencySamples() const noexcept override;
    [[nodiscard]] bool consumeLatencyChanged() noexcept override;

    [[nodiscard]] bool acceptsMidi() const noexcept override;
    [[nodiscard]] bool isInstrument() const noexcept override;
    void setProcessingMode(bool offline) noexcept override;
    void setTransportContext(const dsp::TransportContext& ctx) noexcept override;

    [[nodiscard]] uint32_t getParameterCount() const noexcept override;
    bool setParameterNormalized(uint32_t paramId, double value) noexcept override;
    [[nodiscard]] double getParameterNormalized(uint32_t paramId) const noexcept override;

    [[nodiscard]] std::vector<uint8_t> saveState() const override;
    bool loadState(const std::vector<uint8_t>& state) override;

    void process(dsp::AudioBuffer& buffer, BufferSize numFrames) noexcept override;
    void processWithMidi(dsp::AudioBuffer& buffer,
                         const midi::MidiBuffer& midiIn,
                         BufferSize numFrames) noexcept override;

    /// Resolves the actual dynamic library binary inside a .vst3 bundle directory.
    [[nodiscard]] static std::string resolveModuleBinaryPath(const std::string& bundlePath);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace atlas::vst3
