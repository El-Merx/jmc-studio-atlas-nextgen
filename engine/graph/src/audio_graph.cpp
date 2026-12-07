#include <thread>
#include <chrono>
#include <functional>
#include "atlas/graph/audio_graph.hpp"
#include "atlas/core/wav_writer.hpp"
#include "atlas/dsp/jmc_signal_fx.hpp"

#include <algorithm>
#include <cmath>

namespace atlas::graph {

size_t AudioGraph::addTrack(std::string name) {
    TrackNode node;
    node.name = std::move(name);
    tracks_.push_back(std::move(node));
    return tracks_.size() - 1;
}

size_t AudioGraph::addBus(std::string name) {
    BusNode b;
    b.name = std::move(name);
    buses_.push_back(std::move(b));
    return buses_.size() - 1;
}

void AudioGraph::attachDefaultSignalFx(size_t trackIndex, bool initiallyBypassed) {
    if (trackIndex >= tracks_.size()) return;
    auto chain = dsp::createDefaultJmcSignalFxChain(initiallyBypassed);
    auto& inserts = tracks_[trackIndex].inserts;
    inserts.insert(inserts.end(), chain.begin(), chain.end());
}

bool AudioGraph::moveTrackInsert(size_t trackIndex, size_t fromIdx, size_t toIdx) {
    if (trackIndex >= tracks_.size()) return false;
    auto guard = beginStructuralMutation();
    auto& ins = tracks_[trackIndex].inserts;
    if (fromIdx >= ins.size() || toIdx >= ins.size() || fromIdx == toIdx) return false;
    auto item = std::move(ins[fromIdx]);
    ins.erase(ins.begin() + static_cast<std::ptrdiff_t>(fromIdx));
    ins.insert(ins.begin() + static_cast<std::ptrdiff_t>(toIdx), std::move(item));
    return true;
}

bool AudioGraph::removeTrackInsert(size_t trackIndex, size_t insertIdx) {
    if (trackIndex >= tracks_.size()) return false;
    auto guard = beginStructuralMutation();
    auto& ins = tracks_[trackIndex].inserts;
    if (insertIdx >= ins.size()) return false;
    ins.erase(ins.begin() + static_cast<std::ptrdiff_t>(insertIdx));
    recalculatePdc();
    return true;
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
            if (proc) proc->prepare(sampleRate_, maxBlockSize_, 2);
        }
    }

    directMix_.allocate(2, maxBlockSize);
    directDelay_.prepare(2, maxPdcSamples_);
    masterMix_.allocate(2, maxBlockSize);
    for (auto& b : buses_) {
        b.scratchBuffer.allocate(2, maxBlockSize);
        b.pdcDelayLine.prepare(2, maxPdcSamples_);
        for (auto& proc : b.inserts) {
            if (proc) proc->prepare(sampleRate_, maxBlockSize_, 2);
        }
    }

    for (auto& proc : masterInserts_) {
        if (proc) proc->prepare(sampleRate_, maxBlockSize_, 2);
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

    // HIGH-04: bus insert latency. Highest-latency bus defines the reference; faster buses and the
    // direct Track->Master path are delayed to match so parallel (e.g. compression) paths stay phase-aligned.
    uint32_t maxBusLat = 0;
    for (auto& b : buses_) {
        uint32_t bl = 0;
        for (const auto& proc : b.inserts) {
            if (proc && !proc->isBypassed() && !isTemporarilyBypassedForTracking(*proc)) bl += proc->getLatencySamples();
        }
        b.reportedInsertLatency = bl;
        maxBusLat = std::max(maxBusLat, bl);
    }
    for (auto& b : buses_) {
        b.appliedPdcDelay = maxBusLat - b.reportedInsertLatency;
        b.pdcDelayLine.setDelaySamples(b.appliedPdcDelay);
    }
    directPdcDelay_ = maxBusLat;
    directDelay_.setDelaySamples(maxBusLat);
    maxTrackLatency += maxBusLat;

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
        if (t.instrument) t.instrument->reset();
        for (auto& proc : t.inserts) {
            if (proc) proc->reset();
        }
    }
    directDelay_.reset();
    for (auto& b : buses_) {
        b.pdcDelayLine.reset();
        for (auto& proc : b.inserts) {
            if (proc) proc->reset();
        }
    }
    for (auto& proc : masterInserts_) {
        if (proc) proc->reset();
    }
}

void AudioGraph::processBlock(SamplePos timelinePos,
                              const dsp::AudioBuffer* liveInputs,
                              dsp::AudioBuffer& masterOut,
                              BufferSize numFrames,
                              core::RtTelemetry* telemetry,
                              const midi::MidiBuffer* liveMidiInput) noexcept {
    masterOut.clear(numFrames);
    if (mutationDepth_.load(std::memory_order_acquire) != 0) {
        return;
    }
    rtInProcessBlock_.store(true, std::memory_order_seq_cst);
    if (mutationDepth_.load(std::memory_order_seq_cst) != 0) {
        rtInProcessBlock_.store(false, std::memory_order_release);
        return;
    }
    processBlockInternal(timelinePos, liveInputs, masterOut, numFrames, telemetry, liveMidiInput);
    rtInProcessBlock_.store(false, std::memory_order_release);
}

void AudioGraph::processBlockInternal(SamplePos timelinePos,
                                      const dsp::AudioBuffer* liveInputs,
                                      dsp::AudioBuffer& masterOut,
                                      BufferSize numFrames,
                                      core::RtTelemetry* telemetry,
                                      const midi::MidiBuffer* liveMidiInput) noexcept {
    masterOut.clear(numFrames);
    directMix_.clear(numFrames);
    masterMix_.clear(numFrames);
    for (auto& b : buses_) {
        b.scratchBuffer.clear(numFrames);
    }

    bool anySolo = false;
    for (const auto& t : tracks_) {
        if (t.solo) {
            anySolo = true;
            break;
        }
    }

    constexpr float kPiOver4 = 0.7853981633974483f;
    constexpr float kSqrt2 = 1.4142135623730951f;
    const auto& activeTempoMap = tempoMapBuf_.readRT();
    const auto& tempoEntry = activeTempoMap.entryAt(timelinePos);
    const double currentBpm = (activeTempoMap.size() > 1) ? tempoEntry.bpm : bpm_.load(std::memory_order_acquire);
    const uint8_t tsNum = (activeTempoMap.size() > 1) ? static_cast<uint8_t>(tempoEntry.numerator) : timeSigNum_.load(std::memory_order_acquire);
    const uint8_t tsDen = (activeTempoMap.size() > 1) ? static_cast<uint8_t>(tempoEntry.denominator) : timeSigDen_.load(std::memory_order_acquire);
    const bool monitorOnly = monitorOnly_.load(std::memory_order_acquire);

    bool pdcDirty = false;
    for (auto& t : tracks_) {
        if (t.instrument && t.instrument->consumeLatencyChanged()) pdcDirty = true;
        for (auto& p : t.inserts) if (p && p->consumeLatencyChanged()) pdcDirty = true;
    }
    for (auto& b : buses_) {
        for (auto& p : b.inserts) if (p && p->consumeLatencyChanged()) pdcDirty = true;
    }
    for (auto& p : masterInserts_) {
        if (p && p->consumeLatencyChanged()) pdcDirty = true;
    }
    if (pdcDirty) {
        recalculatePdc();
    }

    dsp::TransportContext tctx;
    tctx.sampleRate = sampleRate_ > 0.0 ? sampleRate_ : 48000.0;
    tctx.projectTimeSamples = timelinePos;
    tctx.tempoBpm = currentBpm;
    tctx.timeSigNumerator = static_cast<int32_t>(tsNum > 0 ? tsNum : 4);
    tctx.timeSigDenominator = static_cast<int32_t>(tsDen > 0 ? tsDen : 4);
    const double sec = static_cast<double>(timelinePos) / tctx.sampleRate;
    tctx.projectTimeQuarterNotes = sec * (currentBpm / 60.0);
    const double qnPerBar = static_cast<double>(tctx.timeSigNumerator) * (4.0 / static_cast<double>(tctx.timeSigDenominator));
    tctx.barPositionQuarterNotes = (qnPerBar > 0.0)
        ? (std::floor(tctx.projectTimeQuarterNotes / qnPerBar) * qnPerBar)
        : 0.0;
    tctx.isPlaying = (!monitorOnly) && transportPlaying_.load(std::memory_order_acquire);
    tctx.isRecording = (!monitorOnly) && transportRecording_.load(std::memory_order_acquire);

    for (auto& t : tracks_) {
        t.scratchBuffer.clear(numFrames);

        // 1) Mix non-destructive recorded audio clips at timelinePos
        for (const auto& clip : t.clips) {
            if (monitorOnly) break;
            const SamplePos clipLen = clip.lengthFrames();
            if (clipLen <= 0 || clip.samples.empty()) continue;
            const SamplePos clipEnd = clip.timelineStart + clipLen;
            const SamplePos blockEnd = timelinePos + static_cast<SamplePos>(numFrames);
            if (blockEnd <= clip.timelineStart || timelinePos >= clipEnd) continue;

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
            // CRIT-06: mono tracks must never bleed the adjacent physical input.
            const float* inR = (t.recordChannels >= 2 && t.inputChannelOffset + 1 < liveInputs->channels())
                                   ? liveInputs->channelData(t.inputChannelOffset + 1)
                                   : inL;
            float* dstL = t.scratchBuffer.channelData(0);
            float* dstR = t.scratchBuffer.channelData(1);
            for (BufferSize i = 0; i < numFrames; ++i) {
                dstL[i] += inL[i];
                dstR[i] += inR[i];
            }
        }

        // 3) MIDI sequencing + Virtual Instrument
        if (t.instrument && !t.instrument->isBypassed()) {
            t.scratchMidi.clear();
            for (const auto& mclip : t.midiClips) {
                if (monitorOnly) break;
                if (activeTempoMap.size() > 1) {
                    mclip.collectEventsForBlockRT(timelinePos, numFrames, sampleRate_, activeTempoMap, t.scratchMidi);
                } else {
                    mclip.collectEventsForBlockRT(timelinePos, numFrames, sampleRate_, currentBpm, t.scratchMidi);
                }
            }
            if ((t.recordArmed || t.inputMonitoring) && liveMidiInput != nullptr) {
                for (size_t e = 0; e < liveMidiInput->size(); ++e) {
                    t.scratchMidi.addEvent((*liveMidiInput)[e]);
                }
            }
            t.scratchMidi.sortBySampleOffset();
            t.instrument->setTransportContext(tctx);
            t.instrument->processWithMidi(t.scratchBuffer, t.scratchMidi, numFrames);
        }

        // 4) Track insert FX chain
        for (auto& proc : t.inserts) {
            if (proc && !isTemporarilyBypassedForTracking(*proc)) {
                proc->setTransportContext(tctx);
                proc->process(t.scratchBuffer, numFrames);
            }
        }

        // 5) Plugin Delay Compensation (PDC)
        t.pdcDelayLine.process(t.scratchBuffer, numFrames);

        // 6) Mute/solo gating
        const bool audible = (!t.mute) && (!anySolo || t.solo);
        if (!audible) {
            continue;
        }

        // 7) Pre-fader sends -> Aux Buses
        for (const auto& send : t.sends) {
            if (send.preFader && send.targetBusIndex < buses_.size() && send.sendGainLinear > 0.0f) {
                buses_[send.targetBusIndex].scratchBuffer.addFrom(t.scratchBuffer, numFrames, send.sendGainLinear);
            }
        }

        // 8) Sample-accurate automated gain + pan -> Master & Post-fader sends
        const bool hasVolAuto = !t.volumeAutomation.empty();
        const bool hasPanAuto = !t.panAutomation.empty();
        float* mL = directMix_.channelData(0);
        float* mR = directMix_.channelData(1);
        float* sL = t.scratchBuffer.channelData(0);
        float* sR = t.scratchBuffer.channelData(1);

        if (!hasVolAuto && !hasPanAuto) {
            const float clampedPan = std::clamp(t.pan.load(), -1.0f, 1.0f);
            const float angle = (clampedPan + 1.0f) * kPiOver4;
            const float gL = t.gainLinear * std::cos(angle) * kSqrt2;
            const float gR = t.gainLinear * std::sin(angle) * kSqrt2;
            // 1-block linear ramp avoids zipper noise when UI changes gain/pan (audit MED-02).
            const float startL = (t.lastGL_ < 0.0f) ? gL : t.lastGL_;
            const float startR = (t.lastGR_ < 0.0f) ? gR : t.lastGR_;
            const float stepL = (gL - startL) / static_cast<float>(numFrames);
            const float stepR = (gR - startR) / static_cast<float>(numFrames);
            for (BufferSize i = 0; i < numFrames; ++i) {
                sL[i] *= startL + stepL * static_cast<float>(i + 1);
                sR[i] *= startR + stepR * static_cast<float>(i + 1);
                mL[i] += sL[i];
                mR[i] += sR[i];
            }
            t.lastGL_ = gL;
            t.lastGR_ = gR;
        } else {
            t.lastGL_ = t.lastGR_ = -1.0f;
            for (BufferSize i = 0; i < numFrames; ++i) {
                const SamplePos sampleT = timelinePos + static_cast<SamplePos>(i);
                const float g = hasVolAuto ? t.volumeAutomation.evaluateAt(sampleT, t.gainLinear.load()) : t.gainLinear.load();
                const float p = std::clamp(hasPanAuto ? t.panAutomation.evaluateAt(sampleT, t.pan.load()) : t.pan.load(), -1.0f, 1.0f);
                const float angle = (p + 1.0f) * kPiOver4;
                sL[i] *= g * std::cos(angle) * kSqrt2;
                sR[i] *= g * std::sin(angle) * kSqrt2;
                mL[i] += sL[i];
                mR[i] += sR[i];
            }
        }

        // 9) Post-fader sends -> Aux Buses
        for (const auto& send : t.sends) {
            if (!send.preFader && send.targetBusIndex < buses_.size() && send.sendGainLinear > 0.0f) {
                buses_[send.targetBusIndex].scratchBuffer.addFrom(t.scratchBuffer, numFrames, send.sendGainLinear);
            }
        }
    }

    // 10) Process Aux/Submix/Cue Buses: routeToMaster -> masterMix_; independent Cue -> physical pair
    for (auto& b : buses_) {
        for (auto& proc : b.inserts) {
            if (proc && !isTemporarilyBypassedForTracking(*proc)) {
                proc->setTransportContext(tctx);
                proc->process(b.scratchBuffer, numFrames);
            }
        }
        b.pdcDelayLine.process(b.scratchBuffer, numFrames);
        if (b.mute) continue;
        const float clampedPan = std::clamp(b.pan.load(), -1.0f, 1.0f);
        const float angle = (clampedPan + 1.0f) * kPiOver4;
        const float gL = b.gainLinear * std::cos(angle) * kSqrt2;
        const float gR = b.gainLinear * std::sin(angle) * kSqrt2;
        const float* bL = b.scratchBuffer.channelData(0);
        const float* bR = b.scratchBuffer.channelData(1);

        if (b.routeToMaster.load()) {
            float* mL = masterMix_.channelData(0);
            float* mR = masterMix_.channelData(1);
            for (BufferSize i = 0; i < numFrames; ++i) {
                mL[i] += bL[i] * gL;
                mR[i] += bR[i] * gR;
            }
        } else {
            const ChannelCount pairOff = b.outputChannelOffset.load();
            if (pairOff < masterOut.channels()) {
                float* oL = masterOut.channelData(pairOff);
                float* oR = (pairOff + 1 < masterOut.channels()) ? masterOut.channelData(pairOff + 1) : nullptr;
                for (BufferSize i = 0; i < numFrames; ++i) {
                    oL[i] += bL[i] * gL;
                    if (oR) oR[i] += bR[i] * gR;
                }
            }
        }
    }

    directDelay_.process(directMix_, numFrames);
    masterMix_.addFrom(directMix_, numFrames, 1.0f);

    // 11) Master insert chain
    for (auto& proc : masterInserts_) {
        if (proc && !isTemporarilyBypassedForTracking(*proc)) {
            proc->setTransportContext(tctx);
            proc->process(masterMix_, numFrames);
        }
    }

    // 12) Master fader (with optional automation)
    const float baseMGain = masterGain_.load(std::memory_order_acquire);
    const bool hasMasterAuto = !masterVolumeAutomation_.empty();
    float* mL = masterMix_.channelData(0);
    float* mR = masterMix_.channelData(1);
    if (hasMasterAuto) {
        for (BufferSize i = 0; i < numFrames; ++i) {
            const float g = masterVolumeAutomation_.evaluateAt(timelinePos + static_cast<SamplePos>(i), baseMGain);
            mL[i] *= g;
            mR[i] *= g;
        }
    } else if (baseMGain != 1.0f) {
        for (BufferSize i = 0; i < numFrames; ++i) {
            mL[i] *= baseMGain;
            mR[i] *= baseMGain;
        }
    }

    // Route Master stereo bus to selected physical output pair (fallback to 0-1 on 2-ch offline export)
    const ChannelCount hwOutCh = masterOut.channels();
    if (hwOutCh > 0) {
        ChannelCount mOff = masterOutputChannelOffset_.load(std::memory_order_acquire);
        if (mOff + 1 >= hwOutCh) mOff = 0;
        float* hwL = masterOut.channelData(mOff);
        float* hwR = (mOff + 1 < hwOutCh) ? masterOut.channelData(mOff + 1) : nullptr;
        for (BufferSize i = 0; i < numFrames; ++i) {
            hwL[i] += mL[i];
            if (hwR) hwR[i] += mR[i];
        }
    }

    // 13) RT telemetry (peaks + clipping detection on Master stereo bus)
    if (telemetry != nullptr) {
        uint64_t clipped = 0;
        const float pL = masterMix_.peakAmplitude(0, numFrames, clipped);
        const float pR = masterMix_.peakAmplitude(1, numFrames, clipped);
        telemetry->updatePeaks(pL, pR, clipped);
    }
}

SamplePos AudioGraph::renderOfflineStreaming(SamplePos startPos,
                                             SamplePos totalFrames,
                                             BufferSize blockSize,
                                             SamplePos maxTailFrames,
                                             bool realTimeBounce,
                                             const OfflineSink& sink) {
    auto guard = beginStructuralMutation();

    const auto prevMode = qualityMode();
    const BufferSize prevMaxBlockSize = maxBlockSize_;
    const uint32_t prevThresh = lowLatencyThreshold_.load(std::memory_order_acquire);
    // Real-time bounce keeps plugins in their live processing mode (for RT-only VST3 plugins).
    if (!realTimeBounce) setQualityMode(ProcessingQualityMode::HighQualityMix, prevThresh);

    for (auto& t : tracks_) {
        if (t.instrument) t.instrument->setProcessingMode(!realTimeBounce);
        for (auto& p : t.inserts) if (p) p->setProcessingMode(!realTimeBounce);
    }
    for (auto& bus : buses_) {
        for (auto& p : bus.inserts) if (p) p->setProcessingMode(!realTimeBounce);
    }
    for (auto& p : masterInserts_) if (p) p->setProcessingMode(!realTimeBounce);

    prepare(sampleRate_, blockSize, maxPdcSamples_);
    reset();

    const SamplePos maxTotal = totalFrames + std::max<SamplePos>(0, maxTailFrames);
    dsp::AudioBuffer blockOut(2, blockSize);
    SamplePos rendered = 0;
    constexpr float kTailSilenceThreshold = 1.58489e-5f; // -96 dBFS
    uint32_t consecutiveSilentBlocks = 0;
    const auto t0 = std::chrono::steady_clock::now();

    while (rendered < maxTotal) {
        const BufferSize thisBlock = static_cast<BufferSize>(
            std::min<SamplePos>(blockSize, maxTotal - rendered));
        processBlockInternal(startPos + rendered, nullptr, blockOut, thisBlock, nullptr, nullptr);

        const float* l = blockOut.channelData(0);
        const float* r = blockOut.channelData(1);
        if (sink && !sink(l, r, thisBlock)) break;
        rendered += thisBlock;

        if (realTimeBounce) {
            // 1x wall-clock pacing for plugins that only render correctly in real time.
            const auto due = t0 + std::chrono::duration<double>(static_cast<double>(rendered) / sampleRate_);
            std::this_thread::sleep_until(due);
        }

        // If past main region and rendering effect tail, stop once decayed below -96 dBFS
        if (rendered >= totalFrames && maxTailFrames > 0) {
            uint64_t dummy = 0;
            const float peak = std::max(blockOut.peakAmplitude(0, thisBlock, dummy),
                                        blockOut.peakAmplitude(1, thisBlock, dummy));
            if (peak < kTailSilenceThreshold) {
                if (++consecutiveSilentBlocks >= 4) break;
            } else {
                consecutiveSilentBlocks = 0;
            }
        }
    }

    for (auto& t : tracks_) {
        if (t.instrument) t.instrument->setProcessingMode(false);
        for (auto& p : t.inserts) if (p) p->setProcessingMode(false);
    }
    for (auto& bus : buses_) {
        for (auto& p : bus.inserts) if (p) p->setProcessingMode(false);
    }
    for (auto& p : masterInserts_) if (p) p->setProcessingMode(false);
    setQualityMode(prevMode, prevThresh);
    // CRIT-05: restore live scratch buffer sizing (offline blockSize may be smaller).
    prepare(sampleRate_, std::max(prevMaxBlockSize, blockSize), maxPdcSamples_);
    reset();
    return rendered;
}

dsp::AudioBuffer AudioGraph::renderOfflineToBuffer(SamplePos startPos,
                                                   SamplePos totalFrames,
                                                   BufferSize blockSize,
                                                   SamplePos maxTailFrames) {
    std::vector<float> outL, outR;
    renderOfflineStreaming(startPos, totalFrames, blockSize, maxTailFrames, false,
                           [&](const float* l, const float* r, BufferSize n) {
                               outL.insert(outL.end(), l, l + n);
                               outR.insert(outR.end(), r, r + n);
                               return true;
                           });
    dsp::AudioBuffer fullOut(2, static_cast<BufferSize>(outL.size()));
    std::copy(outL.begin(), outL.end(), fullOut.channelData(0));
    std::copy(outR.begin(), outR.end(), fullOut.channelData(1));
    return fullOut;
}

SamplePos AudioGraph::renderOfflineToWavFrames(const std::string& wavPath,
                                         SamplePos startPos,
                                         SamplePos totalFrames,
                                         BufferSize blockSize,
                                         SamplePos maxTailFrames,
                                         bool realTimeBounce) {
    core::WavWriter writer;
    if (!writer.open(wavPath, static_cast<uint32_t>(sampleRate_), 2)) return -1;
    std::vector<float> interleaved(static_cast<size_t>(blockSize) * 2, 0.0f);
    bool ok = true;
    // Streaming: O(blockSize) RAM regardless of project length (HIGH-08).
    const SamplePos frames = renderOfflineStreaming(
        startPos, totalFrames, blockSize, maxTailFrames, realTimeBounce,
        [&](const float* l, const float* r, BufferSize n) {
            for (BufferSize i = 0; i < n; ++i) {
                interleaved[static_cast<size_t>(i) * 2] = l[i];
                interleaved[static_cast<size_t>(i) * 2 + 1] = r[i];
            }
            ok = writer.writeInterleavedFloat(interleaved.data(), n);
            return ok;
        });
    if (!ok || !writer.close()) return -1;
    return frames;
}

bool AudioGraph::renderOfflineToWav(const std::string& wavPath, SamplePos startPos, SamplePos totalFrames,
                                    BufferSize blockSize, SamplePos maxTailFrames) {
    return renderOfflineToWavFrames(wavPath, startPos, totalFrames, blockSize, maxTailFrames, false) >= 0;
}

} // namespace atlas::graph
