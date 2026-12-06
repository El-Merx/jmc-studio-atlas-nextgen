#include "AtlasSessionController.hpp"

#include <chrono>
#include <cmath>

namespace atlas::ui {

AtlasSessionController::AtlasSessionController() {
    createReferenceSession();
    // Prepare 8 synthetic reference preview frames (until live camera/file frames are fed)
    previewSourceFrames_.resize(8);
    for (size_t i = 0; i < 8; ++i) {
        previewSourceFrames_[i].allocate(320, 180);
        const uint8_t baseR = static_cast<uint8_t>(28 + (i * 27) % 180);
        const uint8_t baseG = static_cast<uint8_t>(45 + (i * 41) % 160);
        const uint8_t baseB = static_cast<uint8_t>(85 + (i * 23) % 150);
        for (uint32_t y = 0; y < 180; ++y) {
            for (uint32_t x = 0; x < 320; ++x) {
                const size_t idx = (static_cast<size_t>(y) * 320 + x) * 4;
                previewSourceFrames_[i].pixels[idx + 0] = static_cast<uint8_t>(std::min<int>(255, baseR + (x / 8)));
                previewSourceFrames_[i].pixels[idx + 1] = static_cast<uint8_t>(std::min<int>(255, baseG + (y / 4)));
                previewSourceFrames_[i].pixels[idx + 2] = baseB;
                previewSourceFrames_[i].pixels[idx + 3] = 255;
            }
        }
    }
}

AtlasSessionController::~AtlasSessionController() {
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
                                             BufferSize bufferSize) {
    closeAudioEngine();

    if (backendKey == "asio") backend_ = std::make_unique<audio::AsioBackend>();
    else if (backendKey == "wasapi-shared") backend_ = std::make_unique<audio::WasapiBackend>(false);
    else if (backendKey == "wasapi-exclusive") backend_ = std::make_unique<audio::WasapiBackend>(true);
    else backend_ = std::make_unique<audio::LoopbackSimBackend>(64, 64, false);

    audio::AudioStreamConfig cfg;
    cfg.deviceId = deviceId;
    cfg.sampleRate = sr;
    cfg.bufferSize = bufferSize;
    cfg.inputChannels = 2;
    cfg.outputChannels = 2;
    cfg.exclusiveMode = (backendKey == "wasapi-exclusive");

    auto rtCb = [this](const dsp::AudioBuffer& in, dsp::AudioBuffer& out, BufferSize n) {
        const auto t0 = std::chrono::steady_clock::now();
        out.clear(n);

        if (clock_.isRunning()) {
            const SamplePos pos = clock_.position();
            if (metronome_.isInCountIn()) {
                metronome_.processRT(pos, out, n);
            } else {
                if (recorder_.isRecording()) {
                    const size_t dropped = recorder_.pushInputsRT(in, n);
                    if (dropped > 0) telemetry_.diskDropSampleCount.fetch_add(dropped, std::memory_order_relaxed);
                }
                graph_.processBlock(pos, &in, out, n, &telemetry_, nullptr);
                if (metronome_.isEnabled()) {
                    metronome_.processRT(pos, out, n);
                }
                clock_.advance(n);
            }
        } else {
            // Live input monitoring while stopped
            graph_.processBlock(clock_.position(), &in, out, n, &telemetry_, nullptr);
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
    activeBudgetUs_.store(static_cast<uint64_t>((1e6 * actualBuf) / actualSr), std::memory_order_release);

    clock_.configure(actualSr, meta_.bpm, meta_.timeSigNum, meta_.timeSigDen);
    graph_.prepare(actualSr, actualBuf);
    metronome_.prepare(actualSr);
    telemetry_.reset();

    if (!backend_->start()) {
        backend_->close();
        backend_.reset();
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
    audioActive_.store(false, std::memory_order_release);
}

bool AtlasSessionController::openAsioControlPanel() {
    return backend_ ? backend_->openControlPanel() : false;
}

void AtlasSessionController::play() {
    clock_.setTransportState(core::TransportState::Playing);
}

void AtlasSessionController::stop() {
    stopRecording();
    clock_.setTransportState(core::TransportState::Stopped);
    clock_.setPosition(0);
    graph_.reset();
}

bool AtlasSessionController::startRecording(uint32_t countInBars) {
    std::vector<core::ArmedTrackSpec> armed;
    for (size_t i = 0; i < graph_.trackCount(); ++i) {
        if (graph_.track(i).recordArmed) {
            core::ArmedTrackSpec spec;
            spec.trackIndex = i;
            spec.wavPath = "atlas_rec_track_" + std::to_string(i + 1) + ".wav";
            spec.inputChannelStart = graph_.track(i).inputChannelOffset;
            spec.channelCount = 1;
            armed.push_back(spec);
        }
    }
    if (armed.empty()) return false;

    const auto lat = currentLatency();
    if (!recorder_.start(armed, static_cast<uint32_t>(meta_.sampleRate), clock_.position(), lat.totalRoundTripSamples())) {
        return false;
    }
    if (countInBars > 0) {
        metronome_.startCountIn(countInBars, clock_.position());
    }
    clock_.setTransportState(core::TransportState::Recording);
    return true;
}

void AtlasSessionController::stopRecording() {
    if (recorder_.isRecording()) {
        recorder_.stop();
    }
}

void AtlasSessionController::setBpm(double bpm) {
    meta_.bpm = bpm;
    graph_.setBpm(bpm);
    clock_.configure(meta_.sampleRate, bpm, meta_.timeSigNum, meta_.timeSigDen);
    core::TempoMap tm;
    tm.setInitial(bpm, meta_.timeSigNum, meta_.timeSigDen);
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

void AtlasSessionController::createReferenceSession() {
    meta_ = project::ProjectMetadata{};
    meta_.projectName = "ATLAS Reference Session";
    meta_.sampleRate = 48000.0;
    meta_.bufferSize = audio::kRecommendedDefaultBufferSize; // 256 samples
    meta_.bpm = 120.0;

    graph_.clear();
    graph_.setBpm(meta_.bpm);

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

    // 4 Reference Video Takes
    videoClips_.clear();
    for (uint32_t i = 0; i < 4; ++i) {
        video::VideoClipTrack vc;
        vc.name = "Toma Cámara " + std::to_string(i + 1);
        vc.slotIndex = i;
        vc.durationSec = 10.0;
        vc.sourceFps = 30.0;
        videoClips_.push_back(std::move(vc));
    }
    videoCompositor_.setCanvas(video::AspectRatioMode::Landscape_16_9,
                               video::LayoutTemplate::Grid_4,
                               video::PreviewQuality::Quarter);
}

bool AtlasSessionController::saveProject(const std::string& path) {
    return project::saveProjectAtomic(path, meta_, graph_);
}

bool AtlasSessionController::loadProject(const std::string& path) {
    project::ProjectMetadata m;
    graph_.clear();
    if (!project::loadProject(path, m, graph_)) return false;
    meta_ = m;
    graph_.prepare(meta_.sampleRate, meta_.bufferSize);
    return true;
}

void AtlasSessionController::setVideoSettings(video::AspectRatioMode aspect,
                                              video::LayoutTemplate tpl,
                                              video::PreviewQuality preview) {
    videoCompositor_.setCanvas(aspect, tpl, preview);
}

video::VideoFrameRGBA AtlasSessionController::renderVideoPreviewFrame() {
    std::vector<const video::VideoFrameRGBA*> ptrs;
    const size_t n = std::min(videoClips_.size(), previewSourceFrames_.size());
    for (size_t i = 0; i < n; ++i) {
        ptrs.push_back(&previewSourceFrames_[i]);
    }
    video::VideoFrameRGBA out;
    videoCompositor_.composeFrame(ptrs, videoClips_, out);
    return out;
}

video::UnifiedExportResult AtlasSessionController::exportUnifiedMaster(const video::UnifiedExportSettings& settings) {
    auto provider = [this](double, std::vector<const video::VideoFrameRGBA*>& outSlots) {
        const size_t n = std::min(videoClips_.size(), previewSourceFrames_.size());
        for (size_t i = 0; i < n; ++i) outSlots.push_back(&previewSourceFrames_[i]);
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
