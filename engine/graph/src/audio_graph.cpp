#include "atlas/graph/audio_graph.hpp"
#include "atlas/core/wav_writer.hpp"

#include <algorithm>
#include <cmath>

namespace atlas::graph {

size_t AudioGraph::addTrack(std::string name) {
    TrackNode node;
    node.name = std::move(name);
    tracks_.push_back(std::move(node));
    return tracks_.size() - 1;
}

void AudioGraph::addMasterInsert(std::shared_ptr<dsp::IAudioProcessor> proc) {
    if (proc) {
        masterInserts_.push_back(std::move(proc));
    }
}

void AudioGraph::setQualityMode(ProcessingQualityMode mode, uint32_t lowLatencyThresholdSamples) noexcept {
    qualityMode_.store(static_cast<uint32_t>(mode), std::memory_order_release);
    lowLatencyThreshold_.store(lowLatencyThresholdSamples, std::memory_order_release);
    recalculatePdc();
}

bool AudioGraph::isTemporarilyBypassedForTracking(const dsp::IAudioProcessor& proc) const noexcept {
    if (qualityMode() != ProcessingQualityMode::LowLatencyTracking) {
        return false;
    }
    if (proc.isBypassed()) {
        return false;
    }
    return proc.getLatencySamples() > lowLatencyThreshold_.load(std::memory_order_acquire);
}

std::vector<BypassedPluginNotice> AudioGraph::lowLatencyBypassedPlugins() const {
    std::vector<BypassedPluginNotice> notices;
    if (qualityMode() != ProcessingQualityMode::LowLatencyTracking) {
        return notices;
    }
    const uint32_t threshold = lowLatencyThreshold_.load(std::memory_order_acquire);
    for (size_t i = 0; i < tracks_.size(); ++i) {
        const auto& t = tracks_[i];
        for (const auto& proc : t.inserts) {
            if (proc && isTemporarilyBypassedForTracking(*proc)) {
                notices.push_back(BypassedPluginNotice{
                    i, t.name, std::string(proc->name()), proc->getLatencySamples(), threshold});
            }
        }
    }
    for (const auto& proc : masterInserts_) {
        if (proc && isTemporarilyBypassedForTracking(*proc)) {
            notices.push_back(BypassedPluginNotice{
                tracks_.size(), "Master", std::string(proc->name()), proc->getLatencySamples(), threshold});
        }
    }
    return notices;
}

void AudioGraph::prepare(SampleRate sampleRate, BufferSize maxBlockSize, uint32_t maxPdcSamples) {
    sampleRate_ = sampleRate;
    maxBlockSize_ = maxBlockSize;
    maxPdcSamples_ = maxPdcSamples;

    for (auto& t : tracks_) {
        t.scratchBuffer.allocate(2, maxBlockSize);
        t.pdcDelayLine.prepare(2, maxPdcSamples_);
        if (t.instrument) {
            t.instrument->prepare(sampleRate_, maxBlockSize_, 2);
        }
        for (auto& proc : t.inserts) {
            if (proc) {
                proc->prepare(sampleRate_, maxBlockSize_, 2);
            }
        }
    }

    for (auto& proc : masterInserts_) {
        if (proc) {
            proc->prepare(sampleRate_, maxBlockSize_, 2);
        }
    }

    recalculatePdc();
}

void AudioGraph::recalculatePdc() noexcept {
    uint32_t maxTrackLatency = 0;
    for (auto& t : tracks_) {
        uint32_t trackLat = 0;
        if (t.instrument && !t.instrument->isBypassed()) {
            trackLat += t.instrument->getLatencySamples();
        }
        for (const auto& proc : t.inserts) {
            if (proc && !proc->isBypassed() && !isTemporarilyBypassedForTracking(*proc)) {
                trackLat += proc->getLatencySamples();
            }
        }
        t.reportedInsertLatency = trackLat;
        if (trackLat > maxTrackLatency) {
            maxTrackLatency = trackLat;
        }
    }

    for (auto& t : tracks_) {
        const uint32_t comp = maxTrackLatency - t.reportedInsertLatency;
        t.appliedPdcDelay = comp;
        t.pdcDelayLine.setDelaySamples(comp);
    }

    uint32_t masterLat = 0;
    for (const auto& proc : masterInserts_) {
        if (proc && !proc->isBypassed() && !isTemporarilyBypassedForTracking(*proc)) {
            masterLat += proc->getLatencySamples();
        }
    }

    totalLatencySamples_ = maxTrackLatency + masterLat;
}

void AudioGraph::reset() noexcept {
    for (auto& t : tracks_) {
        t.pdcDelayLine.reset();
        t.scratchMidi.clear();
        if (t.instrument) {
            t.instrument->reset();
        }
        for (auto& proc : t.inserts) {
            if (proc) {
                proc->reset();
            }
        }
    }
    for (auto& proc : masterInserts_) {
        if (proc) {
            proc->reset();
        }
    }
}

void AudioGraph::processBlock(SamplePos timelinePos,
                              const dsp::AudioBuffer* liveInputs,
                              dsp::AudioBuffer& masterOut,
                              BufferSize numFrames,
                              core::RtTelemetry* telemetry,
                              const midi::MidiBuffer* liveMidiInput) noexcept {
    masterOut.clear(numFrames);

    bool anySolo = false;
    for (const auto& t : tracks_) {
        if (t.solo) {
            anySolo = true;
            break;
        }
    }

    constexpr float kPiOver4 = 0.7853981633974483f;
    constexpr float kSqrt2 = 1.4142135623730951f;
    const double currentBpm = bpm_.load(std::memory_order_acquire);

    for (auto& t : tracks_) {
        t.scratchBuffer.clear(numFrames);

        // 1) Mix non-destructive recorded audio clips at timelinePos
        for (const auto& clip : t.clips) {
            const SamplePos clipLen = clip.lengthFrames();
            if (clipLen <= 0 || clip.samples.empty()) {
                continue;
            }
            const SamplePos clipEnd = clip.timelineStart + clipLen;
            const SamplePos blockEnd = timelinePos + static_cast<SamplePos>(numFrames);

            if (blockEnd <= clip.timelineStart || timelinePos >= clipEnd) {
                continue;
            }

            const SamplePos overlapStart = std::max(timelinePos, clip.timelineStart);
            const SamplePos overlapEnd = std::min(blockEnd, clipEnd);
            const BufferSize dstOffset = static_cast<BufferSize>(overlapStart - timelinePos);
            const SamplePos srcOffset = overlapStart - clip.timelineStart;
            const BufferSize count = static_cast<BufferSize>(overlapEnd - overlapStart);

            float* dstL = t.scratchBuffer.channelData(0);
            float* dstR = t.scratchBuffer.channelData(1);
            const float* srcL = clip.samples[0].data() + srcOffset;
            const float* srcR = (clip.samples.size() >= 2 ? clip.samples[1].data() : clip.samples[0].data()) + srcOffset;

            for (BufferSize i = 0; i < count; ++i) {
                dstL[dstOffset + i] += srcL[i];
                dstR[dstOffset + i] += srcR[i];
            }
        }

        // 2) Add live hardware input ONLY if inputMonitoring is enabled
        if (t.inputMonitoring && liveInputs != nullptr && liveInputs->channels() > t.inputChannelOffset) {
            const float* inL = liveInputs->channelData(t.inputChannelOffset);
            const float* inR = (t.inputChannelOffset + 1 < liveInputs->channels())
                                   ? liveInputs->channelData(t.inputChannelOffset + 1)
                                   : inL;
            float* dstL = t.scratchBuffer.channelData(0);
            float* dstR = t.scratchBuffer.channelData(1);
            for (BufferSize i = 0; i < numFrames; ++i) {
                dstL[i] += inL[i];
                dstR[i] += inR[i];
            }
        }

        // 3) Collect sample-accurate MIDI events (clips + live MIDI if armed/monitored) and run Virtual Instrument
        if (t.instrument && !t.instrument->isBypassed()) {
            t.scratchMidi.clear();
            for (const auto& mclip : t.midiClips) {
                mclip.collectEventsForBlockRT(timelinePos, numFrames, sampleRate_, currentBpm, t.scratchMidi);
            }
            if ((t.recordArmed || t.inputMonitoring) && liveMidiInput != nullptr) {
                for (size_t e = 0; e < liveMidiInput->size(); ++e) {
                    t.scratchMidi.addEvent((*liveMidiInput)[e]);
                }
            }
            t.scratchMidi.sortBySampleOffset();
            t.instrument->processWithMidi(t.scratchBuffer, t.scratchMidi, numFrames);
        }

        // 4) Run track insert FX chain (respecting Low-Latency Tracking temporary bypass)
        for (auto& proc : t.inserts) {
            if (proc && !isTemporarilyBypassedForTracking(*proc)) {
                proc->process(t.scratchBuffer, numFrames);
            }
        }

        // 5) Apply Plugin Delay Compensation (PDC)
        t.pdcDelayLine.process(t.scratchBuffer, numFrames);

        // 6) Check mute/solo gating before summing to Master
        const bool audible = (!t.mute) && (!anySolo || t.solo);
        if (!audible) {
            continue;
        }

        // 7) Apply track gain + constant-power pan and sum into Master bus
        const float clampedPan = std::clamp(t.pan, -1.0f, 1.0f);
        const float angle = (clampedPan + 1.0f) * kPiOver4;
        const float gL = t.gainLinear * std::cos(angle) * kSqrt2;
        const float gR = t.gainLinear * std::sin(angle) * kSqrt2;

        float* mL = masterOut.channelData(0);
        float* mR = masterOut.channelData(1);
        const float* sL = t.scratchBuffer.channelData(0);
        const float* sR = t.scratchBuffer.channelData(1);
        for (BufferSize i = 0; i < numFrames; ++i) {
            mL[i] += sL[i] * gL;
            mR[i] += sR[i] * gR;
        }
    }

    // 8) Master insert chain
    for (auto& proc : masterInserts_) {
        if (proc && !isTemporarilyBypassedForTracking(*proc)) {
            proc->process(masterOut, numFrames);
        }
    }

    // 9) Master fader
    const float mGain = masterGain_.load(std::memory_order_acquire);
    if (mGain != 1.0f) {
        float* mL = masterOut.channelData(0);
        float* mR = masterOut.channelData(1);
        for (BufferSize i = 0; i < numFrames; ++i) {
            mL[i] *= mGain;
            mR[i] *= mGain;
        }
    }

    // 10) RT telemetry (peaks + clipping detection)
    if (telemetry != nullptr) {
        uint64_t clipped = 0;
        const float pL = masterOut.peakAmplitude(0, numFrames, clipped);
        const float pR = masterOut.peakAmplitude(1, numFrames, clipped);
        telemetry->updatePeaks(pL, pR, clipped);
    }
}

dsp::AudioBuffer AudioGraph::renderOfflineToBuffer(SamplePos startPos,
                                                   SamplePos totalFrames,
                                                   BufferSize blockSize) {
    const auto prevMode = qualityMode();
    const uint32_t prevThresh = lowLatencyThreshold_.load(std::memory_order_acquire);
    setQualityMode(ProcessingQualityMode::HighQualityMix, prevThresh);

    for (auto& t : tracks_) {
        if (t.instrument) t.instrument->setProcessingMode(true);
        for (auto& p : t.inserts) if (p) p->setProcessingMode(true);
    }
    for (auto& p : masterInserts_) if (p) p->setProcessingMode(true);

    prepare(sampleRate_, blockSize, maxPdcSamples_);
    reset();

    dsp::AudioBuffer fullOut(2, static_cast<BufferSize>(totalFrames));
    dsp::AudioBuffer blockOut(2, blockSize);

    SamplePos rendered = 0;
    while (rendered < totalFrames) {
        const BufferSize thisBlock = static_cast<BufferSize>(
            std::min<SamplePos>(blockSize, totalFrames - rendered));
        processBlock(startPos + rendered, nullptr, blockOut, thisBlock, nullptr, nullptr);

        for (ChannelCount c = 0; c < 2; ++c) {
            std::copy_n(blockOut.channelData(c), thisBlock, fullOut.channelData(c) + rendered);
        }
        rendered += thisBlock;
    }

    for (auto& t : tracks_) {
        if (t.instrument) t.instrument->setProcessingMode(false);
        for (auto& p : t.inserts) if (p) p->setProcessingMode(false);
    }
    for (auto& p : masterInserts_) if (p) p->setProcessingMode(false);
    setQualityMode(prevMode, prevThresh);

    return fullOut;
}

bool AudioGraph::renderOfflineToWav(const std::string& wavPath,
                                    SamplePos startPos,
                                    SamplePos totalFrames,
                                    BufferSize blockSize) {
    core::WavWriter writer;
    if (!writer.open(wavPath, static_cast<uint32_t>(sampleRate_), 2)) {
        return false;
    }

    const auto fullOut = renderOfflineToBuffer(startPos, totalFrames, blockSize);
    std::vector<float> interleaved(static_cast<size_t>(blockSize) * 2, 0.0f);

    SamplePos written = 0;
    while (written < totalFrames) {
        const BufferSize n = static_cast<BufferSize>(
            std::min<SamplePos>(blockSize, totalFrames - written));
        const float* l = fullOut.channelData(0) + written;
        const float* r = fullOut.channelData(1) + written;
        for (BufferSize i = 0; i < n; ++i) {
            interleaved[static_cast<size_t>(i) * 2] = l[i];
            interleaved[static_cast<size_t>(i) * 2 + 1] = r[i];
        }
        if (!writer.writeInterleavedFloat(interleaved.data(), n)) {
            return false;
        }
        written += n;
    }

    return writer.close();
}

} // namespace atlas::graph
