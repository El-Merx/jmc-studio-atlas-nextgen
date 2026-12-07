#include <cstring>
#include "AtlasSessionController.hpp"

#include "atlas/core/wav_reader.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>

namespace fs = std::filesystem;

namespace atlas::ui {

AtlasSessionController::AtlasSessionController() {
    createReferenceSession();
}

AtlasSessionController::~AtlasSessionController() {
    closeMidiInput();
    closeAllLiveCameras();
    closeAudioEngine();
}

std::vector<audio::AudioDeviceInfo> AtlasSessionController::listAudioDevices(const std::string& backendKey) {
    if (backendKey == "asio") {
        audio::AsioBackend b;
        return b.enumerateDevices();
    }
    if (backendKey == "wasapi-shared") {
        audio::WasapiBackend b(false);
        return b.enumerateDevices();
    }
    if (backendKey == "wasapi-exclusive") {
        audio::WasapiBackend b(true);
        return b.enumerateDevices();
    }
    audio::LoopbackSimBackend b;
    return b.enumerateDevices();
}

bool AtlasSessionController::openAudioEngine(const std::string& backendKey,
                                             const std::string& deviceId,
                                             SampleRate sr,
                                             BufferSize bufferSize,
                                             ChannelCount requestedInputs,
                                             ChannelCount requestedOutputs,
                                             const std::string& outputDeviceId) {
    closeAudioEngine();

    if (backendKey == "asio") backend_ = std::make_unique<audio::AsioBackend>();
    else if (backendKey == "wasapi-shared") backend_ = std::make_unique<audio::WasapiBackend>(false);
    else if (backendKey == "wasapi-exclusive") backend_ = std::make_unique<audio::WasapiBackend>(true);
    else backend_ = std::make_unique<audio::LoopbackSimBackend>(64, 64, false);

    // Query device capabilities so we open all physical inputs/outputs instead of hardcoding 2x2.
    ChannelCount resolvedIn = requestedInputs;
    ChannelCount resolvedOut = requestedOutputs;
    const auto devices = backend_->enumerateDevices();
    for (const auto& d : devices) {
        if (deviceId.empty() || d.id == deviceId || d.name == deviceId) {
            if (resolvedIn == 0 && d.maxInputChannels > 0) resolvedIn = d.maxInputChannels;
            if (outputDeviceId.empty() && resolvedOut == 0 && d.maxOutputChannels > 0) resolvedOut = d.maxOutputChannels;
        }
        if (!outputDeviceId.empty() && (d.id == outputDeviceId || d.name == outputDeviceId)) {
            if (resolvedOut == 0 && d.maxOutputChannels > 0) resolvedOut = d.maxOutputChannels;
        }
    }
    if (resolvedIn == 0) resolvedIn = 2;
    if (resolvedOut == 0) resolvedOut = 2;
    resolvedIn = std::min<ChannelCount>(resolvedIn, 64);
    resolvedOut = std::min<ChannelCount>(resolvedOut, 64);

    audio::AudioStreamConfig cfg;
    cfg.deviceId = deviceId;
    cfg.outputDeviceId = outputDeviceId;
    cfg.sampleRate = sr;
    cfg.bufferSize = bufferSize;
    cfg.inputChannels = resolvedIn;
    cfg.outputChannels = resolvedOut;
    cfg.exclusiveMode = (backendKey == "wasapi-exclusive");

    auto rtCb = [this](const dsp::AudioBuffer& in, dsp::AudioBuffer& out, BufferSize n) {
        const auto t0 = std::chrono::steady_clock::now();
        out.clear(n);

        // Drain live physical/virtual MIDI input lock-free (zero RT allocations)
        rtLiveMidi_.clear();
        midiInput_.drainToBufferRT(rtLiveMidi_);
        const midi::MidiBuffer* liveMidiPtr = rtLiveMidi_.empty() ? nullptr : &rtLiveMidi_;

        if (clock_.isRunning()) {
            const SamplePos pos = clock_.position();
            if (metronome_.isInCountIn()) {
                // HIGH-03: live monitoring stays active during count-in; at the exact sample where the
                // count-in ends the remainder of this block is processed/recorded as timeline audio.
                const BufferSize consumed = static_cast<BufferSize>(
                    std::min<SamplePos>(metronome_.countInRemainingSamples(), static_cast<SamplePos>(n)));
                graph_.setMonitorOnly(true);
                if (consumed > 0) graph_.processBlock(pos, &in, out, consumed, &telemetry_, liveMidiPtr);
                graph_.setMonitorOnly(false);
                const BufferSize tail = n - consumed;
                if (tail > 0 && rtInScratch_.maxFrames() >= tail) {
                    for (ChannelCount c = 0; c < in.channels() && c < rtInScratch_.channels(); ++c) {
                        std::memcpy(rtInScratch_.channelData(c), in.channelData(c) + consumed, tail * sizeof(float));
                    }
                    if (recorder_.isRecording()) {
                        const size_t dropped = recorder_.pushInputsRT(rtInScratch_, tail);
                        if (dropped > 0) telemetry_.diskDropSampleCount.fetch_add(dropped, std::memory_order_relaxed);
                    }
                    graph_.processBlock(pos, &rtInScratch_, rtOutScratch_, tail, &telemetry_, nullptr);
                    for (ChannelCount c = 0; c < rtOutScratch_.channels() && c < out.channels(); ++c) {
                        float* d = out.channelData(c) + consumed;
                        const float* s = rtOutScratch_.channelData(c);
                        for (BufferSize i = 0; i < tail; ++i) d[i] += s[i];
                    }
                    clock_.advance(tail);
                }
                metronome_.processRT(pos, out, n);
            } else {
                if (recorder_.isRecording()) {
                    const size_t dropped = recorder_.pushInputsRT(in, n);
                    if (dropped > 0) telemetry_.diskDropSampleCount.fetch_add(dropped, std::memory_order_relaxed);
                }
                if (liveMidiPtr && midiRecording_.load(std::memory_order_relaxed)) {
                    for (size_t i = 0; i < liveMidiPtr->size(); ++i) {
                        const auto& ev = (*liveMidiPtr)[i];
                        RecordedMidiEvent rec{pos + static_cast<SamplePos>(ev.sampleOffset), ev};
                        (void)midiRecordRing_.push(rec);
                    }
                }
                graph_.processBlock(pos, &in, out, n, &telemetry_, liveMidiPtr);
                if (metronome_.isEnabled()) {
                    metronome_.processRT(pos, out, n);
                }
                clock_.advance(n);
            }
        } else {
            // Live input monitoring + live MIDI synth audition while stopped
            graph_.processBlock(clock_.position(), &in, out, n, &telemetry_, liveMidiPtr);
        }

        const auto t1 = std::chrono::steady_clock::now();
        const uint64_t durUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        telemetry_.recordCallbackDuration(durUs, activeBudgetUs_.load(std::memory_order_relaxed));
    };

    if (!backend_->open(cfg, rtCb)) {
        backend_.reset();
        return false;
    }

    const SampleRate actualSr = backend_->actualSampleRate() > 0.0 ? backend_->actualSampleRate() : sr;
    const BufferSize actualBuf = backend_->actualBufferSize() > 0 ? backend_->actualBufferSize() : bufferSize;
    meta_.sampleRate = actualSr;
    meta_.bufferSize = actualBuf;
    activeInputChannels_ = resolvedIn;
    activeOutputChannels_ = resolvedOut;
    activeBackendKey_ = backendKey;
    activeDeviceId_ = deviceId;
    activeOutputDeviceId_ = outputDeviceId;
    activeRequestedSr_ = actualSr;
    activeRequestedBuf_ = actualBuf;
    activeRequestedIn_ = requestedInputs;
    activeRequestedOut_ = requestedOutputs;
    activeBudgetUs_.store(static_cast<uint64_t>((1e6 * actualBuf) / actualSr), std::memory_order_release);

    rtInScratch_.allocate(resolvedIn, actualBuf);
    rtOutScratch_.allocate(resolvedOut, actualBuf);
    {
        auto guard = graph_.beginStructuralMutation();
        clock_.configure(actualSr, meta_.bpm, meta_.timeSigNum, meta_.timeSigDen);
        graph_.prepare(actualSr, actualBuf);
        metronome_.prepare(actualSr);
    }
    telemetry_.reset();

    if (!backend_->start()) {
        backend_->close();
        backend_.reset();
        activeInputChannels_ = 0;
        activeOutputChannels_ = 0;
        return false;
    }
    audioActive_.store(true, std::memory_order_release);
    return true;
}

void AtlasSessionController::closeAudioEngine() {
    stopRecording();
    stop();
    if (backend_) {
        backend_->stop();
        backend_->close();
        backend_.reset();
    }
    activeInputChannels_ = 0;
    activeOutputChannels_ = 0;
    audioActive_.store(false, std::memory_order_release);
}

bool AtlasSessionController::openAsioControlPanel() {
    return backend_ ? backend_->openControlPanel() : false;
}

bool AtlasSessionController::pollDeviceHealthAndRecover(std::string* outStatus) {
    bool recovered = false;
    if (backend_ && backend_->hasResetRequest()) {
        const std::string key = activeBackendKey_;
        const BufferSize reqBuf = (key == "asio" || key == "loopback") ? 0 : activeRequestedBuf_;
        const SampleRate reqSr = backend_->actualSampleRate() > 0.0
            ? backend_->actualSampleRate()
            : activeRequestedSr_;
        const std::string inId = activeDeviceId_;
        const std::string outId = activeOutputDeviceId_;
        const ChannelCount inCh = activeRequestedIn_;
        const ChannelCount outCh = activeRequestedOut_;

        const bool ok = openAudioEngine(key, inId, reqSr, reqBuf, inCh, outCh, outId);
        if (outStatus) {
            *outStatus = ok
                ? ("Dispositivo de audio recuperado (buffer=" + std::to_string(meta_.bufferSize) + " muestras).")
                : "Error al reabrir dispositivo de audio tras reset/desconexión.";
        }
        recovered = ok;
    }

    for (uint32_t s = 0; s < video::VideoCompositor::kMaxSimultaneousTakes; ++s) {
        if (liveCameras_[s] && liveCameras_[s]->isOpen() && liveCameras_[s]->isDeviceLost()) {
            closeLiveCamera(s);
            if (outStatus && outStatus->empty()) {
                *outStatus = "Cámara en Slot " + std::to_string(s + 1) + " desconectada.";
            }
        }
    }
    return recovered;
}

std::vector<midi::MidiInputDeviceInfo> AtlasSessionController::listMidiInputDevices() const {
    return midi::MidiInputDevice::enumerateDevices();
}

bool AtlasSessionController::openMidiInput(const std::string& deviceId) {
    return midiInput_.open(deviceId);
}

void AtlasSessionController::closeMidiInput() {
    midiInput_.close();
}

size_t AtlasSessionController::addAudioTrack(const std::string& name,
                                             ChannelCount physicalInputStart,
                                             uint16_t recordChannels) {
    auto guard = graph_.beginStructuralMutation();
    const size_t idx = graph_.addTrack(name);
    auto& t = graph_.track(idx);
    t.inputChannelOffset = physicalInputStart;
    t.recordChannels = (recordChannels >= 2) ? 2 : 1;
    graph_.attachDefaultSignalFx(idx, true);
    graph_.prepare(meta_.sampleRate, meta_.bufferSize);
    return idx;
}

size_t AtlasSessionController::addMidiTrack(const std::string& name) {
    auto guard = graph_.beginStructuralMutation();
    const size_t idx = graph_.addTrack(name);
    graph_.track(idx).instrument = std::make_shared<midi::AtlasPianoInstrument>();
    graph_.attachDefaultSignalFx(idx, true);
    graph_.prepare(meta_.sampleRate, meta_.bufferSize);
    return idx;
}

size_t AtlasSessionController::addBackingTrack(const std::string& name) {
    auto guard = graph_.beginStructuralMutation();
    const size_t idx = graph_.addTrack(name);
    graph_.track(idx).isBackingTrack = true;
    graph_.attachDefaultSignalFx(idx, true);
    graph_.prepare(meta_.sampleRate, meta_.bufferSize);
    return idx;
}

size_t AtlasSessionController::addBus(const std::string& name,
                                      bool routeToMaster,
                                      ChannelCount outputChannelOffset) {
    auto guard = graph_.beginStructuralMutation();
    const size_t idx = graph_.addBus(name);
    auto& b = graph_.bus(idx);
    b.routeToMaster = routeToMaster;
    b.outputChannelOffset = outputChannelOffset;
    graph_.prepare(meta_.sampleRate, meta_.bufferSize);
    return idx;
}

bool AtlasSessionController::setTrackInput(size_t trackIdx,
                                           ChannelCount physicalInputStart,
                                           uint16_t recordChannels) {
    if (trackIdx >= graph_.trackCount()) return false;
    auto guard = graph_.beginStructuralMutation();
    auto& t = graph_.track(trackIdx);
    t.inputChannelOffset = physicalInputStart;
    t.recordChannels = (recordChannels >= 2) ? 2 : 1;
    return true;
}

bool AtlasSessionController::importAudioFileToTrack(size_t trackIdx,
                                                    const std::string& filePath,
                                                    SamplePos timelineStart,
                                                    std::string* outError) {
    if (trackIdx >= graph_.trackCount()) {
        if (outError) *outError = "Índice de pista inválido.";
        return false;
    }
    graph::AudioClip clip;
    if (!core::importAudioFileAsClip(filePath, timelineStart, static_cast<uint32_t>(meta_.sampleRate), clip)) {
        const std::string err = "No se pudo importar el archivo de audio (WAV/FLAC/MP3): " + filePath;
        if (outError) *outError = err;
        lastError_ = err;
        return false;
    }
    auto guard = graph_.beginStructuralMutation();
    if (trackIdx >= graph_.trackCount()) return false;
    graph_.track(trackIdx).clips.push_back(std::move(clip));
    return true;
}

bool AtlasSessionController::importStandardMidiFile(size_t trackIdx,
                                                    const std::string& midiPath,
                                                    bool applyTempoMap) {
    if (trackIdx >= graph_.trackCount()) return false;
    midi::SmfDocument doc;
    if (!midi::readStandardMidiFile(midiPath, doc) || doc.tracks.empty()) {
        return false;
    }

    if (applyTempoMap && (!doc.tempoEvents.empty() || !doc.timeSignatureEvents.empty())) {
        core::TempoMap tm;
        tm.clear();
        const double initBpm = !doc.tempoEvents.empty() ? doc.tempoEvents.front().bpm : meta_.bpm;
        const uint32_t initNum = !doc.timeSignatureEvents.empty() ? doc.timeSignatureEvents.front().numerator : meta_.timeSigNum;
        const uint32_t initDen = !doc.timeSignatureEvents.empty() ? doc.timeSignatureEvents.front().denominator : meta_.timeSigDen;
        tm.addChange(core::TimeSignatureChange{0, initBpm, initNum, initDen});
        for (size_t i = 1; i < doc.tempoEvents.size(); ++i) {
            const SamplePos sp = tm.tickToSample(doc.tempoEvents[i].tick, doc.ppq, meta_.sampleRate);
            tm.addChange(core::TimeSignatureChange{sp, doc.tempoEvents[i].bpm, initNum, initDen});
        }
        setTempoMap(tm);
    }

    auto guard = graph_.beginStructuralMutation();
    if (trackIdx >= graph_.trackCount()) return false;
    graph_.track(trackIdx).midiClips.push_back(std::move(doc.tracks.front()));
    return true;
}

bool AtlasSessionController::addMidiNote(size_t trackIdx, int64_t startTick, int64_t durationTicks,
                                         uint8_t pitch, uint8_t velocity, uint8_t channel) {
    if (trackIdx >= graph_.trackCount()) return false;
    auto guard = graph_.beginStructuralMutation();
    auto& t = graph_.track(trackIdx);
    if (t.midiClips.empty()) {
        midi::MidiClip mc;
        mc.name = "MIDI Clip";
        t.midiClips.push_back(std::move(mc));
    }
    t.midiClips.front().addNote(std::max<int64_t>(0, startTick), std::max<int64_t>(1, durationTicks), pitch, velocity, channel);
    return true;
}

bool AtlasSessionController::removeMidiNote(size_t trackIdx, size_t noteIdx) {
    if (trackIdx >= graph_.trackCount()) return false;
    auto guard = graph_.beginStructuralMutation();
    auto& t = graph_.track(trackIdx);
    if (t.midiClips.empty() || noteIdx >= t.midiClips.front().notes.size()) return false;
    t.midiClips.front().notes.erase(t.midiClips.front().notes.begin() + static_cast<std::ptrdiff_t>(noteIdx));
    return true;
}

bool AtlasSessionController::moveMidiNote(size_t trackIdx, size_t noteIdx, int64_t newStartTick, uint8_t newPitch) {
    if (trackIdx >= graph_.trackCount()) return false;
    auto guard = graph_.beginStructuralMutation();
    auto& t = graph_.track(trackIdx);
    if (t.midiClips.empty() || noteIdx >= t.midiClips.front().notes.size()) return false;
    auto& n = t.midiClips.front().notes[noteIdx];
    n.startTick = std::max<int64_t>(0, newStartTick);
    n.pitch = std::min<uint8_t>(newPitch, 127);
    return true;
}

bool AtlasSessionController::resizeMidiNote(size_t trackIdx, size_t noteIdx, int64_t newDurationTicks) {
    if (trackIdx >= graph_.trackCount()) return false;
    auto guard = graph_.beginStructuralMutation();
    auto& t = graph_.track(trackIdx);
    if (t.midiClips.empty() || noteIdx >= t.midiClips.front().notes.size()) return false;
    t.midiClips.front().notes[noteIdx].durationTicks = std::max<int64_t>(1, newDurationTicks);
    return true;
}

bool AtlasSessionController::quantizeTrackMidi(size_t trackIdx, int64_t gridTicks, double strength) {
    if (trackIdx >= graph_.trackCount()) return false;
    auto guard = graph_.beginStructuralMutation();
    auto& t = graph_.track(trackIdx);
    if (t.midiClips.empty()) return false;
    t.midiClips.front().quantize(gridTicks, strength);
    return true;
}

bool AtlasSessionController::insertVst3Effect(size_t trackIdx,
                                              const std::string& bundlePath,
                                              const std::string& classUidHex,
                                              std::string* outError) {
    if (trackIdx >= graph_.trackCount()) {
        if (outError) *outError = "Invalid track index.";
        return false;
    }
    auto vst = std::make_shared<vst3::Vst3PluginInstance>();
    if (!vst->load(bundlePath, classUidHex)) {
        if (outError) *outError = vst->lastError();
        return false;
    }
    vst->prepare(meta_.sampleRate, meta_.bufferSize, 2);

    auto guard = graph_.beginStructuralMutation();
    graph_.track(trackIdx).inserts.push_back(std::move(vst));
    graph_.recalculatePdc();
    return true;
}

bool AtlasSessionController::removeTrackInsert(size_t trackIdx, size_t insertIdx) {
    return graph_.removeTrackInsert(trackIdx, insertIdx);
}

bool AtlasSessionController::moveTrackInsert(size_t trackIdx, size_t fromIdx, size_t toIdx) {
    return graph_.moveTrackInsert(trackIdx, fromIdx, toIdx);
}

bool AtlasSessionController::loadVst3Instrument(size_t trackIdx,
                                                const std::string& bundlePath,
                                                const std::string& classUidHex,
                                                std::string* outError) {
    if (trackIdx >= graph_.trackCount()) {
        if (outError) *outError = "Invalid track index.";
        return false;
    }
    auto vst = std::make_shared<vst3::Vst3PluginInstance>();
    if (!vst->load(bundlePath, classUidHex)) {
        if (outError) *outError = vst->lastError();
        return false;
    }
    vst->prepare(meta_.sampleRate, meta_.bufferSize, 2);

    auto guard = graph_.beginStructuralMutation();
    graph_.track(trackIdx).instrument = std::move(vst);
    graph_.recalculatePdc();
    return true;
}

bool AtlasSessionController::openVst3Editor(size_t trackIdx, size_t insertIdx, void* nativeParentHandle) {
    if (trackIdx >= graph_.trackCount()) return false;
    auto& ins = graph_.track(trackIdx).inserts;
    if (insertIdx >= ins.size() || !ins[insertIdx]) return false;
    if (auto vst = std::dynamic_pointer_cast<vst3::Vst3PluginInstance>(ins[insertIdx])) {
        return vst->openEditor(nativeParentHandle);
    }
    return false;
}

bool AtlasSessionController::openVst3InstrumentEditor(size_t trackIdx, void* nativeParentHandle) {
    if (trackIdx >= graph_.trackCount()) return false;
    auto& inst = graph_.track(trackIdx).instrument;
    if (!inst) return false;
    if (auto vst = std::dynamic_pointer_cast<vst3::Vst3PluginInstance>(inst)) {
        return vst->openEditor(nativeParentHandle);
    }
    return false;
}

void AtlasSessionController::setRecordingDirectory(std::string dir) {
    if (!dir.empty()) {
        recordingDir_ = std::move(dir);
    }
}

void AtlasSessionController::play() {
    clock_.setTransportState(core::TransportState::Playing);
    graph_.setTransportActive(true, false);
}

void AtlasSessionController::stop() {
    stopRecording();
    clock_.setTransportState(core::TransportState::Stopped);
    graph_.setTransportActive(false, false);
    clock_.setPosition(0);
    {
        auto guard = graph_.beginStructuralMutation();
        graph_.reset();
    }
}

bool AtlasSessionController::startRecording(uint32_t countInBars) {
    if (isRecording()) return true;
    std::error_code ec;
    lastError_.clear();
    fs::create_directories(recordingDir_, ec);
    if (ec || !fs::is_directory(recordingDir_)) {
        lastError_ = "No se puede crear la carpeta de grabación: " + recordingDir_;
        return false;
    }

    std::vector<core::ArmedTrackSpec> armedAudio;
    armedMidiTracks_.clear();
    for (size_t i = 0; i < graph_.trackCount(); ++i) {
        const auto& t = graph_.track(i);
        if (t.recordArmed) {
            if (t.instrument != nullptr) {
                armedMidiTracks_.push_back(i);
            } else {
                core::ArmedTrackSpec spec;
                spec.trackIndex = i;
                spec.inputChannelStart = t.inputChannelOffset;
                spec.channelCount = (t.recordChannels >= 2) ? 2 : 1;
                armedAudio.push_back(spec);
            }
        }
    }

    std::vector<uint32_t> armedVideoSlots;
    for (uint32_t s = 0; s < video::VideoCompositor::kMaxSimultaneousTakes; ++s) {
        if (videoSlotArmed_[s] && liveCameras_[s] && liveCameras_[s]->isOpen() && liveCameraHubs_[s]) {
            armedVideoSlots.push_back(s);
        }
    }

    if (armedAudio.empty() && armedMidiTracks_.empty() && armedVideoSlots.empty()) {
        lastError_ = "Arma al menos una pista de audio/MIDI o conecta/arma una cámara antes de grabar.";
        return false;
    }

    ++takeCounter_;
    for (auto& spec : armedAudio) {
        spec.wavPath = (fs::path(recordingDir_) /
            ("atlas_take" + std::to_string(takeCounter_) + "_track" + std::to_string(spec.trackIndex + 1) + ".wav")).string();
    }

    const SamplePos recStartSample = clock_.position();
    if (!armedAudio.empty()) {
        const auto lat = currentLatency();
        if (!recorder_.start(armedAudio, static_cast<uint32_t>(meta_.sampleRate),
                             recStartSample, lat.totalRoundTripSamples())) {
            lastError_ = "No se pudieron abrir los archivos WAV de grabación en: " + recordingDir_;
            return false;
        }
    }

    if (!armedMidiTracks_.empty()) {
        RecordedMidiEvent discard{};
        while (midiRecordRing_.pop(discard)) {}
        midiRecordStartSample_ = recStartSample;
        midiRecording_.store(true, std::memory_order_release);
    }

    if (countInBars > 0 && audioActive_.load(std::memory_order_relaxed)) {
        metronome_.startCountIn(countInBars, recStartSample);
    }

    videoRecordStartSample_ = recStartSample;
    videoRecordWallStart_ = std::chrono::steady_clock::now();
    lastRecordedVideoTakes_.clear();

    bool startedAnyVideo = false;
    for (uint32_t s : armedVideoSlots) {
        const auto& cam = liveCameras_[s];
        const uint32_t w = std::max<uint32_t>(160u, cam->actualWidth() & ~1u);
        const uint32_t h = std::max<uint32_t>(90u, cam->actualHeight() & ~1u);
        const uint32_t fpsInt = static_cast<uint32_t>(std::lround(std::clamp(cam->actualFps(), 1.0, 120.0)));
        const std::string mp4Path = (fs::path(recordingDir_) /
            ("atlas_take" + std::to_string(takeCounter_) + "_cam" + std::to_string(s + 1) + ".mp4")).string();

        auto vrec = std::make_unique<video::VideoTakeRecorder>();
        auto clockFn = [this]() -> double {
            if (audioActive_.load(std::memory_order_relaxed)) {
                if (metronome_.isInCountIn()) return -1.0;
                const SamplePos cur = clock_.position();
                if (cur < videoRecordStartSample_ || meta_.sampleRate <= 0.0) return 0.0;
                return static_cast<double>(cur - videoRecordStartSample_) / meta_.sampleRate;
            }
            return std::chrono::duration<double>(
                std::chrono::steady_clock::now() - videoRecordWallStart_).count();
        };

        if (vrec->start(mp4Path, w, h, fpsInt, liveCameraHubs_[s].get(), std::move(clockFn), 8000000)) {
            activeVideoTakePaths_[s] = mp4Path;
            activeVideoTakeFps_[s] = static_cast<double>(fpsInt);
            videoRecorders_[s] = std::move(vrec);
            startedAnyVideo = true;
        } else if (armedAudio.empty() && armedMidiTracks_.empty()) {
            lastError_ = "No se pudo iniciar la grabación de video MP4 en: " + mp4Path;
            return false;
        }
    }
    anyVideoRecording_.store(startedAnyVideo, std::memory_order_release);

    clock_.setTransportState(core::TransportState::Recording);
    graph_.setTransportActive(true, true);
    return true;
}

std::vector<core::RecordedTakeInfo> AtlasSessionController::stopRecording() {
    const bool hadAudio = recorder_.isRecording();
    const bool hadMidi = midiRecording_.exchange(false, std::memory_order_acq_rel);
    const bool hadVideo = anyVideoRecording_.exchange(false, std::memory_order_acq_rel);
    if (!hadAudio && !hadMidi && !hadVideo) {
        return {};
    }

    std::vector<core::RecordedTakeInfo> takes;
    if (hadAudio) {
        takes = recorder_.stop();
        std::vector<std::pair<size_t, graph::AudioClip>> loadedClips;
        for (const auto& take : takes) {
            if (take.trackIndex >= graph_.trackCount() || take.framesWritten == 0) continue;
            graph::AudioClip clip;
            if (!core::loadRecordedTakeAsClip(take.wavPath, take.timelineStartPos,
                                              take.latencyCompensationSamples, clip)) {
                continue;
            }
            clip.sourceFilePath = take.wavPath;
            loadedClips.emplace_back(take.trackIndex, std::move(clip));
        }

        if (!loadedClips.empty()) {
            auto guard = graph_.beginStructuralMutation();
            for (auto& [trackIdx, clip] : loadedClips) {
                if (trackIdx < graph_.trackCount()) {
                    graph_.track(trackIdx).clips.push_back(std::move(clip));
                }
            }
        }
    }

    if (hadMidi && !armedMidiTracks_.empty()) {
        std::vector<RecordedMidiEvent> captured;
        RecordedMidiEvent rec{};
        while (midiRecordRing_.pop(rec)) {
            captured.push_back(rec);
        }
        if (!captured.empty()) {
            midi::MidiClip mc;
            mc.name = "MIDI Take " + std::to_string(takeCounter_);
            mc.timelineStartSample = midiRecordStartSample_;
            mc.ppq = 480;
            const double ticksPerSample = (meta_.bpm / 60.0) * static_cast<double>(mc.ppq) /
                                          std::max(1.0, meta_.sampleRate);

            struct ActiveNote { int64_t startTick{0}; uint8_t vel{100}; uint8_t ch{0}; bool active{false}; };
            std::array<ActiveNote, 128> activeNotes{};
            int64_t maxTick = 480;

            for (const auto& r : captured) {
                const int64_t relSample = std::max<SamplePos>(0, r.samplePos - midiRecordStartSample_);
                const int64_t tick = static_cast<int64_t>(std::llround(static_cast<double>(relSample) * ticksPerSample));
                maxTick = std::max(maxTick, tick);
                if (r.ev.isNoteOn()) {
                    const uint8_t p = std::min<uint8_t>(r.ev.data1, 127);
                    activeNotes[p] = ActiveNote{tick, r.ev.data2, r.ev.channel(), true};
                } else if (r.ev.isNoteOff()) {
                    const uint8_t p = std::min<uint8_t>(r.ev.data1, 127);
                    if (activeNotes[p].active) {
                        const int64_t dur = std::max<int64_t>(60, tick - activeNotes[p].startTick);
                        mc.addNote(activeNotes[p].startTick, dur, p, activeNotes[p].vel, activeNotes[p].ch);
                        activeNotes[p].active = false;
                    }
                } else if (r.ev.isControlChange()) {
                    mc.ccEvents.push_back({tick, r.ev.channel(), r.ev.data1, r.ev.data2});
                }
            }
            for (uint8_t p = 0; p < 128; ++p) {
                if (activeNotes[p].active) {
                    const int64_t dur = std::max<int64_t>(120, maxTick - activeNotes[p].startTick);
                    mc.addNote(activeNotes[p].startTick, dur, p, activeNotes[p].vel, activeNotes[p].ch);
                }
            }

            if (!mc.notes.empty() || !mc.ccEvents.empty()) {
                auto guard = graph_.beginStructuralMutation();
                for (size_t trackIdx : armedMidiTracks_) {
                    if (trackIdx < graph_.trackCount()) {
                        graph_.track(trackIdx).midiClips.push_back(mc);
                    }
                }
            }
        }
        armedMidiTracks_.clear();
    }

    if (hadVideo) {
        const double startSec = (meta_.sampleRate > 0.0)
            ? (static_cast<double>(videoRecordStartSample_) / meta_.sampleRate)
            : 0.0;
        for (uint32_t s = 0; s < video::VideoCompositor::kMaxSimultaneousTakes; ++s) {
            if (!videoRecorders_[s]) continue;
            const auto st = videoRecorders_[s]->stop();
            videoRecorders_[s].reset();
            const std::string mp4Path = activeVideoTakePaths_[s];
            activeVideoTakePaths_[s].clear();
            if (!st.ok || mp4Path.empty()) continue;

            const auto probed = video::probeVideoFile(mp4Path);
            const double dur = (probed.valid && probed.durationSec > 0.0) ? probed.durationSec : st.durationSec;
            const double fps = (probed.valid && probed.fps > 0.0) ? probed.fps : activeVideoTakeFps_[s];

            while (videoClips_.size() <= s) {
                video::VideoClipTrack empty;
                empty.slotIndex = static_cast<uint32_t>(videoClips_.size());
                empty.name = "Slot Cámara " + std::to_string(videoClips_.size() + 1);
                videoClips_.push_back(std::move(empty));
            }
            auto& vc = videoClips_[s];
            vc.slotIndex = s;
            vc.name = fs::path(mp4Path).filename().string();
            vc.sourcePath = mp4Path;
            vc.proxyPath.clear();
            vc.timelineStartSec = startSec;
            vc.durationSec = dur;
            vc.sourceFps = fps;
            vc.visible = true;

            slotDecoders_[s].reset();
            slotDecoderPath_[s].clear();

            RecordedVideoTakeInfo info;
            info.slotIndex = s;
            info.mp4Path = mp4Path;
            info.timelineStartSec = startSec;
            info.durationSec = dur;
            info.fps = fps;
            info.framesWritten = st.framesWritten;
            info.encoder = st.encoder;
            lastRecordedVideoTakes_.push_back(std::move(info));
        }
    }

    graph_.setTransportActive(clock_.isRunning(), false);
    return takes;
}

void AtlasSessionController::setBpm(double bpm) {
    meta_.bpm = bpm;
    graph_.setBpm(bpm);
    clock_.configure(meta_.sampleRate, bpm, meta_.timeSigNum, meta_.timeSigDen);
    core::TempoMap tm = graph_.tempoMap();
    if (tm.size() <= 1) {
        tm.setInitial(bpm, meta_.timeSigNum, meta_.timeSigDen);
        graph_.setTempoMap(tm);
    }
    metronome_.setTempoMap(tm);
}

void AtlasSessionController::setTimeSignature(uint32_t numerator, uint32_t denominator) {
    meta_.timeSigNum = numerator > 0 ? numerator : 4;
    meta_.timeSigDen = denominator > 0 ? denominator : 4;
    graph_.setTimeSignature(meta_.timeSigNum, meta_.timeSigDen);
    clock_.configure(meta_.sampleRate, meta_.bpm, meta_.timeSigNum, meta_.timeSigDen);
    metronome_.setTempoMap(graph_.tempoMap());
}

void AtlasSessionController::setTempoMap(const core::TempoMap& tm) {
    if (tm.size() > 0) {
        meta_.bpm = tm[0].bpm;
        meta_.timeSigNum = tm[0].numerator;
        meta_.timeSigDen = tm[0].denominator;
    }
    graph_.setTempoMap(tm);
    clock_.configure(meta_.sampleRate, meta_.bpm, meta_.timeSigNum, meta_.timeSigDen);
    metronome_.setTempoMap(tm);
}

double AtlasSessionController::tapTempo() {
    const double nowSec = std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const double bpm = tapTempo_.tap(nowSec);
    setBpm(bpm);
    return bpm;
}

void AtlasSessionController::setMetronomeEnabled(bool enabled) {
    metronome_.setEnabled(enabled);
}

void AtlasSessionController::setMetronomeOutputChannelOffset(ChannelCount offset) {
    metronome_.setOutputChannelOffset(offset);
}

void AtlasSessionController::createReferenceSession() {
    auto guard = graph_.beginStructuralMutation();

    meta_ = project::ProjectMetadata{};
    meta_.projectName = "ATLAS Reference Session";
    meta_.sampleRate = 48000.0;
    meta_.bufferSize = audio::kRecommendedDefaultBufferSize; // 256 samples
    meta_.bpm = 120.0;

    graph_.clear();
    graph_.setBpm(meta_.bpm);
    graph_.setTimeSignature(meta_.timeSigNum, meta_.timeSigDen);
    metronome_.setTempoMap(graph_.tempoMap());

    // Aux Reverb Bus
    const size_t revBus = graph_.addBus("Aux Reverb");
    auto rev = std::make_shared<dsp::ReverbProcessor>();
    rev->applyPreset("Vocal Plate");
    rev->setParameters(0.70f, 0.35f, 1.0f, 1.0f);
    graph_.bus(revBus).inserts.push_back(rev);

    // Track 1: Lead Vocal (with all 7 JMC SIGNAL FX initially bypassed)
    const size_t tVoc = graph_.addTrack("Lead Vocal (Audio)");
    graph_.track(tVoc).recordArmed = true;
    graph_.track(tVoc).inputChannelOffset = 0;
    graph_.track(tVoc).recordChannels = 1;
    graph_.attachDefaultSignalFx(tVoc, true);
    graph_.track(tVoc).sends.push_back(graph::SendRoute{revBus, 0.25f, false});

    // Track 2: Piano VSTi
    const size_t tPiano = graph_.addTrack("Studio Piano (VSTi)");
    graph_.track(tPiano).instrument = std::make_shared<midi::AtlasPianoInstrument>();
    graph_.attachDefaultSignalFx(tPiano, true);
    midi::MidiClip pianoClip;
    pianoClip.name = "Intro Chords";
    pianoClip.addNote(0, 960, 60, 96, 0);
    pianoClip.addNote(0, 960, 64, 92, 0);
    pianoClip.addNote(0, 960, 67, 88, 0);
    pianoClip.addNote(960, 960, 65, 96, 0);
    pianoClip.addNote(960, 960, 69, 92, 0);
    pianoClip.addNote(960, 960, 72, 88, 0);
    graph_.track(tPiano).midiClips.push_back(std::move(pianoClip));

    // Track 3: Drums VSTi
    const size_t tDrums = graph_.addTrack("Studio Drums (VSTi)");
    graph_.track(tDrums).instrument = std::make_shared<midi::AtlasDrumInstrument>();
    graph_.attachDefaultSignalFx(tDrums, true);
    midi::MidiClip drumClip;
    drumClip.name = "Basic Groove";
    for (int b = 0; b < 8; ++b) {
        drumClip.addNote(b * 480, 120, (b % 2 == 0) ? 36 : 38, 115, 9);
        drumClip.addNote(b * 480 + 240, 120, 42, 85, 9);
    }
    graph_.track(tDrums).midiClips.push_back(std::move(drumClip));

    // Track 4: Smart Session Backing Track (excluded from video canvas slots!)
    const size_t tBack = graph_.addTrack("Smart Session Backing");
    graph_.track(tBack).isBackingTrack = true;
    graph_.attachDefaultSignalFx(tBack, true);

    // Master Limiter
    auto lim = std::make_shared<dsp::LimiterProcessor>(64);
    lim->applyPreset("Transparent -1 dBTP");
    graph_.addMasterInsert(lim);

    graph_.prepare(meta_.sampleRate, meta_.bufferSize);
    graph_.reset();

    // 4 Video Slots ready for real imported video files or live cameras (zero synthetic frames)
    videoClips_.clear();
    for (uint32_t i = 0; i < 4; ++i) {
        video::VideoClipTrack vc;
        vc.name = "Slot Cámara " + std::to_string(i + 1);
        vc.slotIndex = i;
        vc.durationSec = 0.0;
        vc.sourceFps = 30.0;
        videoClips_.push_back(std::move(vc));
    }
    videoCompositor_.setCanvas(video::AspectRatioMode::Landscape_16_9,
                               video::LayoutTemplate::Grid_4,
                               video::PreviewQuality::Quarter);
}

bool AtlasSessionController::saveProject(const std::string& path) {
    project::ProjectMetadata m = meta_;
    m.videoClips = videoClips_;
    m.aspectMode = static_cast<int>(canvasAspect_);
    m.layoutTemplate = static_cast<int>(canvasLayout_);
    m.previewQuality = static_cast<int>(canvasPreview_);
    return project::saveProjectAtomic(path, m, graph_);
}

bool AtlasSessionController::loadProject(const std::string& path) {
    // Build the new graph OFF the audio thread (plugin DLL loading, WAV decoding), then swap.
    graph::AudioGraph fresh;
    project::ProjectMetadata m;
    if (!project::loadProject(path, m, fresh)) return false;
    graph_.adoptContentFrom(fresh);
    meta_ = m;
    meta_.videoClips.clear();
    videoClips_ = m.videoClips;
    clock_.configure(meta_.sampleRate, meta_.bpm, meta_.timeSigNum, meta_.timeSigDen);
    metronome_.setTempoMap(graph_.tempoMap());
    resetVideoDecoders();
    canvasAspect_ = static_cast<video::AspectRatioMode>(m.aspectMode);
    canvasLayout_ = static_cast<video::LayoutTemplate>(m.layoutTemplate);
    canvasPreview_ = static_cast<video::PreviewQuality>(m.previewQuality);
    videoCompositor_.setCanvas(canvasAspect_, canvasLayout_, canvasPreview_);
    lastLoadReport_ = std::move(m);
    return true;
}

void AtlasSessionController::setVideoSettings(video::AspectRatioMode aspect,
                                              video::LayoutTemplate tpl,
                                              video::PreviewQuality preview) {
    canvasAspect_ = aspect; canvasLayout_ = tpl; canvasPreview_ = preview;
    videoCompositor_.setCanvas(aspect, tpl, preview);
}

bool AtlasSessionController::importVideoClip(uint32_t slotIndex,
                                             const std::string& videoFilePath,
                                             bool generateProxy,
                                             std::string* outError) {
    if (slotIndex >= video::VideoCompositor::kMaxSimultaneousTakes) {
        if (outError) *outError = "Slot index out of range (0..7).";
        return false;
    }
    const video::VideoFileMetadata info = video::probeVideoFile(videoFilePath);
    if (!info.valid) {
        if (outError) *outError = "Failed to probe video file (file unreadable or unsupported): " + videoFilePath;
        return false;
    }

    while (videoClips_.size() <= slotIndex) {
        video::VideoClipTrack empty;
        empty.slotIndex = static_cast<uint32_t>(videoClips_.size());
        empty.name = "Slot Cámara " + std::to_string(videoClips_.size() + 1);
        videoClips_.push_back(std::move(empty));
    }

    auto& vc = videoClips_[slotIndex];
    vc.name = fs::path(videoFilePath).filename().string();
    vc.sourcePath = videoFilePath;
    vc.durationSec = info.durationSec;
    vc.sourceFps = info.fps > 0.0 ? info.fps : 30.0;
    vc.proxyPath.clear();
    resetVideoDecoders();

    if (generateProxy) {
        std::error_code ec;
        const fs::path proxyDir = core::paths::proxiesDir();
        fs::create_directories(proxyDir, ec);
        uint64_t pathHash = 14695981039346656037ull;
        for (unsigned char ch : videoFilePath) {
            pathHash ^= ch;
            pathHash *= 1099511628211ull;
        }
        const std::string proxyName = fs::path(videoFilePath).stem().string() + "_" +
                                      std::to_string(pathHash & 0xFFFFFFFFull) + "_atlas_proxy.mp4";
        const std::string proxyOut = ((!ec && fs::is_directory(proxyDir)) ? (proxyDir / proxyName)
                                                                          : (fs::temp_directory_path() / proxyName)).string();
        if (video::generateVideoProxy(videoFilePath, proxyOut, 640, 360)) {
            vc.proxyPath = proxyOut;
        }
    }
    return true;
}

bool AtlasSessionController::openLiveCamera(uint32_t slotIndex,
                                            const std::string& deviceId,
                                            uint32_t width,
                                            uint32_t height,
                                            double fps,
                                            std::string* outError) {
    if (slotIndex >= video::VideoCompositor::kMaxSimultaneousTakes) {
        if (outError) *outError = "Slot index out of range (0..7).";
        return false;
    }
    closeLiveCamera(slotIndex);
    auto cam = std::make_unique<video::LiveCameraCapture>();
    if (!cam->open(deviceId, width, height, fps)) {
        if (outError) *outError = "Failed to open live camera: " + deviceId;
        return false;
    }
    video::LiveCameraCapture* rawCam = cam.get();
    liveCameras_[slotIndex] = std::move(cam);

    auto hub = std::make_unique<video::LiveFrameHub>();
    hub->start([rawCam](video::VideoFrameRGBA& out) { return rawCam->readFrame(out); });
    liveCameraHubs_[slotIndex] = std::move(hub);
    videoSlotArmed_[slotIndex] = true;

    while (videoClips_.size() <= slotIndex) {
        video::VideoClipTrack empty;
        empty.slotIndex = static_cast<uint32_t>(videoClips_.size());
        videoClips_.push_back(std::move(empty));
    }
    videoClips_[slotIndex].slotIndex = slotIndex;
    videoClips_[slotIndex].name = "Live Cam " + std::to_string(slotIndex + 1);
    return true;
}

void AtlasSessionController::closeLiveCamera(uint32_t slotIndex) {
    if (slotIndex >= liveCameras_.size()) return;
    if (videoRecorders_[slotIndex]) {
        (void)videoRecorders_[slotIndex]->stop();
        videoRecorders_[slotIndex].reset();
    }
    if (liveCameraHubs_[slotIndex]) {
        liveCameraHubs_[slotIndex]->stop();
        liveCameraHubs_[slotIndex].reset();
    }
    if (liveCameras_[slotIndex]) {
        liveCameras_[slotIndex]->close();
        liveCameras_[slotIndex].reset();
    }
    videoSlotArmed_[slotIndex] = false;
}

void AtlasSessionController::closeAllLiveCameras() {
    for (uint32_t i = 0; i < liveCameras_.size(); ++i) {
        closeLiveCamera(i);
    }
}

bool AtlasSessionController::isLiveCameraOpen(uint32_t slotIndex) const noexcept {
    return slotIndex < liveCameras_.size() && liveCameras_[slotIndex] && liveCameras_[slotIndex]->isOpen();
}

void AtlasSessionController::setVideoSlotRecordArmed(uint32_t slotIndex, bool armed) noexcept {
    if (slotIndex < videoSlotArmed_.size()) videoSlotArmed_[slotIndex] = armed;
}

bool AtlasSessionController::isVideoSlotRecordArmed(uint32_t slotIndex) const noexcept {
    return slotIndex < videoSlotArmed_.size() && videoSlotArmed_[slotIndex];
}

void AtlasSessionController::resetVideoDecoders() {
    for (auto& d : slotDecoders_) d.reset();
    for (auto& p : slotDecoderPath_) p.clear();
}

video::VideoFrameRGBA AtlasSessionController::renderVideoPreviewFrame() {
    const uint32_t targetW = std::max<uint32_t>(160, videoCompositor_.outputWidth() / 2);
    const uint32_t targetH = std::max<uint32_t>(90, videoCompositor_.outputHeight() / 2);

    std::vector<const video::VideoFrameRGBA*> ptrs;
    ptrs.reserve(videoClips_.size());
    uint64_t totalDropped = 0;

    const bool playingBackTakes = isPlaying() && !isRecording();

    for (size_t i = 0; i < videoClips_.size() && i < decodedSlotFrames_.size(); ++i) {
        bool hasRealFrame = false;
        const std::string& mediaPath = !videoClips_[i].proxyPath.empty()
            ? videoClips_[i].proxyPath
            : videoClips_[i].sourcePath;
        const bool showLiveCam = (liveCameras_[i] && liveCameras_[i]->isOpen() && liveCameraHubs_[i]) &&
                                 (!playingBackTakes || mediaPath.empty());

        if (showLiveCam) {
            hasRealFrame = liveCameraHubs_[i]->latest(decodedSlotFrames_[i]);
        } else if (mediaPath.empty()) {
            slotDecoders_[i].reset();
            slotDecoderPath_[i].clear();
        } else {
            if (!slotDecoders_[i] || slotDecoderPath_[i] != mediaPath) {
                auto dec = std::make_unique<video::PersistentVideoDecoder>();
                if (dec->open(mediaPath, targetW, targetH, true)) {
                    dec->startAsync();
                    slotDecoders_[i] = std::move(dec);
                } else {
                    slotDecoders_[i].reset();
                }
                slotDecoderPath_[i] = mediaPath;
            }
            if (slotDecoders_[i]) {
                slotDecoders_[i]->setOutputSize(targetW, targetH);
                const double clipTime = std::max(0.0, video::mapAudioClockToVideoSeconds(
                    clock_.position(), meta_.sampleRate, videoClips_[i]));
                slotDecoders_[i]->requestTime(clipTime);
                hasRealFrame = slotDecoders_[i]->latestFrame(clipTime, decodedSlotFrames_[i]) ||
                               decodedSlotFrames_[i].valid();
                totalDropped += slotDecoders_[i]->stats().droppedFrames;
            }
        }
        ptrs.push_back(hasRealFrame ? &decodedSlotFrames_[i] : nullptr);
    }

    video::VideoFrameRGBA out;
    videoCompositor_.composeFrame(ptrs, videoClips_, out);
    resourceMonitor_.recordPreviewFrame();
    resourceMonitor_.setDroppedVideoFrames(totalDropped);
    return out;
}

video::UnifiedExportResult AtlasSessionController::exportUnifiedMaster(const video::UnifiedExportSettings& settings) {
    const uint32_t exportSlotW = (settings.aspect == video::AspectRatioMode::Landscape_16_9) ? 960 : 540;
    const uint32_t exportSlotH = (settings.aspect == video::AspectRatioMode::Landscape_16_9) ? 540 : 960;

    // Dedicated persistent, deterministic (synchronous) decoders: opened once per slot, strictly
    // sequential decode during export (no per-frame process spawn, no seeks).
    auto decoders = std::make_shared<std::vector<std::unique_ptr<video::PersistentVideoDecoder>>>();
    decoders->resize(videoClips_.size());
    auto exportFrames = std::make_shared<std::vector<video::VideoFrameRGBA>>(videoClips_.size());
    auto provider = [this, exportSlotW, exportSlotH, decoders, exportFrames](double timeSec, std::vector<const video::VideoFrameRGBA*>& outSlots) {
        const SamplePos pos = static_cast<SamplePos>(timeSec * meta_.sampleRate);
        for (size_t i = 0; i < videoClips_.size() && i < decoders->size(); ++i) {
            bool hasRealFrame = false;
            if (!videoClips_[i].sourcePath.empty()) {
                if (!(*decoders)[i]) {
                    auto dec = std::make_unique<video::PersistentVideoDecoder>();
                    if (dec->open(videoClips_[i].sourcePath, exportSlotW, exportSlotH, true)) (*decoders)[i] = std::move(dec);
                }
                if ((*decoders)[i]) {
                    const double clipTime = video::mapAudioClockToVideoSeconds(pos, meta_.sampleRate, videoClips_[i]);
                    hasRealFrame = (*decoders)[i]->decodeAt(std::max(0.0, clipTime), (*exportFrames)[i]);
                }
            }
            outSlots.push_back(hasRealFrame ? &(*exportFrames)[i] : nullptr);
        }
    };
    return video::UnifiedMasterExporter::exportSession(graph_, videoClips_, provider, settings);
}

LatencyBreakdown AtlasSessionController::currentLatency() const noexcept {
    if (backend_) {
        return backend_->latencyBreakdown(graph_.totalGraphLatencySamples());
    }
    LatencyBreakdown b;
    b.engineBufferSamples = meta_.bufferSize;
    b.pluginPdcSamples = graph_.totalGraphLatencySamples();
    b.sampleRate = meta_.sampleRate;
    return b;
}

} // namespace atlas::ui
