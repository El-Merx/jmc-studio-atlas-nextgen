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

void AudioGraph::prepare(SampleRate sampleRate, BufferSize maxBlockSize, uint32_t maxPdcSamples) {
    sampleRate_ = sampleRate;
    maxBlockSize_ = maxBlockSize;
    maxPdcSamples_ = maxPdcSamples;

    for (auto& t : tracks_) {
        t.scratchBuffer.allocate(2, maxBlockSize);
        t.pdcDelayLine.prepare(2, maxPdcSamples_);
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
        for (const auto& proc : t.inserts) {
            if (proc && !proc->isBypassed()) {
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
        if (proc && !proc->isBypassed()) {
            masterLat += proc->getLatencySamples();
        }
    }

    totalLatencySamples_ = maxTrackLatency + masterLat;
}

void AudioGraph::reset() noexcept {
    for (auto& t : tracks_) {
        t.pdcDelayLine.reset();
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
                              core::RtTelemetry* telemetry) noexcept {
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

    for (auto& t : tracks_) {
        t.scratchBuffer.clear(numFrames);

        // 1) Mix non-destructive recorded clips at timelinePos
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

        // 3) Run track insert FX chain (runs even when muted/unmonitored to preserve filter/delay state)
        for (auto& proc : t.inserts) {
            if (proc) {
                proc->process(t.scratchBuffer, numFrames);
            }
        }

        // 4) Apply Plugin Delay Compensation (PDC)
        t.pdcDelayLine.process(t.scratchBuffer, numFrames);

        // 5) Check mute/solo gating before summing to Master
        const bool audible = (!t.mute) && (!anySolo || t.solo);
        if (!audible) {
            continue;
        }

        // 6) Apply track gain + constant-power pan and sum into Master bus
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

    // 7) Master insert chain
    for (auto& proc : masterInserts_) {
        if (proc) {
            proc->process(masterOut, numFrames);
        }
    }

    // 8) Master fader
    const float mGain = masterGain_.load(std::memory_order_acquire);
    if (mGain != 1.0f) {
        float* mL = masterOut.channelData(0);
        float* mR = masterOut.channelData(1);
        for (BufferSize i = 0; i < numFrames; ++i) {
            mL[i] *= mGain;
            mR[i] *= mGain;
        }
    }

    // 9) RT telemetry (peaks + clipping detection)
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
    prepare(sampleRate_, blockSize, maxPdcSamples_);
    reset();

    dsp::AudioBuffer fullOut(2, static_cast<BufferSize>(totalFrames));
    dsp::AudioBuffer blockOut(2, blockSize);

    SamplePos rendered = 0;
    while (rendered < totalFrames) {
        const BufferSize thisBlock = static_cast<BufferSize>(
            std::min<SamplePos>(blockSize, totalFrames - rendered));
        processBlock(startPos + rendered, nullptr, blockOut, thisBlock, nullptr);

        for (ChannelCount c = 0; c < 2; ++c) {
            std::copy_n(blockOut.channelData(c), thisBlock, fullOut.channelData(c) + rendered);
        }
        rendered += thisBlock;
    }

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

    prepare(sampleRate_, blockSize, maxPdcSamples_);
    reset();

    dsp::AudioBuffer blockOut(2, blockSize);
    std::vector<float> interleaved(static_cast<size_t>(blockSize) * 2, 0.0f);

    SamplePos rendered = 0;
    while (rendered < totalFrames) {
        const BufferSize thisBlock = static_cast<BufferSize>(
            std::min<SamplePos>(blockSize, totalFrames - rendered));
        processBlock(startPos + rendered, nullptr, blockOut, thisBlock, nullptr);

        const float* l = blockOut.channelData(0);
        const float* r = blockOut.channelData(1);
        for (BufferSize i = 0; i < thisBlock; ++i) {
            interleaved[static_cast<size_t>(i) * 2] = l[i];
            interleaved[static_cast<size_t>(i) * 2 + 1] = r[i];
        }
        if (!writer.writeInterleavedFloat(interleaved.data(), thisBlock)) {
            return false;
        }
        rendered += thisBlock;
    }

    return writer.close();
}

} // namespace atlas::graph
