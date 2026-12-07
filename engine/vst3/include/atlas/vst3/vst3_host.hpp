#pragma once

#include "atlas/dsp/processor.hpp"
#include "atlas/vst3/plugin_registry.hpp"

#include <memory>
#include <string>
#include <vector>

namespace atlas::vst3 {

struct Vst3ParameterInfo {
    uint32_t id{0};
    std::string title;
    double defaultNormalized{0.0};
    bool canAutomate{false};
};

/// Real Steinberg VST3 (SDK 3.8+ MIT) Plugin Instance Host.
/// Implements dsp::IAudioProcessor so VST3 effects and VSTi instruments plug directly
/// into ATLAS's unified AudioGraph for both Real-Time playback and Offline Master export.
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

    /// Native editor GUI hosting (Windows HWND / Linux X11).
    bool openEditor(void* nativeParentHandle);
    void closeEditor();
    [[nodiscard]] bool hasEditor() const noexcept;

    // IAudioProcessor interface
    [[nodiscard]] std::string_view name() const noexcept override;
    void prepare(SampleRate sampleRate, BufferSize maxBlockSize, ChannelCount channels) override;
    void reset() noexcept override;
    [[nodiscard]] uint32_t getLatencySamples() const noexcept override;

    [[nodiscard]] bool acceptsMidi() const noexcept override;
    [[nodiscard]] bool isInstrument() const noexcept override;
    void setProcessingMode(bool offline) noexcept override;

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
