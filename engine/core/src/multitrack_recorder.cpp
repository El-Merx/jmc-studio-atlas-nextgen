#include "atlas/core/multitrack_recorder.hpp"

#include <algorithm>
#include <chrono>

namespace atlas::core {

MultitrackRecorder::MultitrackRecorder(size_t perTrackRingSamples)
    : perTrackRingSamples_(perTrackRingSamples) {}

MultitrackRecorder::~MultitrackRecorder() {
    stop();
}

bool MultitrackRecorder::start(const std::vector<ArmedTrackSpec>& tracks,
                               uint32_t sampleRate,
                               SamplePos startTimelinePos,
                               uint32_t latencyCompensationSamples) {
    stop();
    if (tracks.empty() || sampleRate == 0) {
        return false;
    }

    slots_.clear();
    slots_.reserve(tracks.size());

    for (const auto& spec : tracks) {
        if (spec.channelCount == 0 || spec.channelCount > 2) {
            slots_.clear();
            return false;
        }
        auto slot = std::make_unique<TrackSlot>(spec, perTrackRingSamples_);
        if (!slot->writer.open(spec.wavPath, sampleRate, spec.channelCount)) {
            slots_.clear();
            return false;
        }
        // Preallocate scratch for up to 8192 frames * 2 channels so RT never allocates
        slot->rtInterleaveScratch.assign(8192u * spec.channelCount, 0.0f);
        slots_.push_back(std::move(slot));
    }

    startTimelinePos_ = startTimelinePos;
    latencyCompSamples_ = latencyCompensationSamples;
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&MultitrackRecorder::workerLoop, this);
    return true;
}

std::vector<RecordedTakeInfo> MultitrackRecorder::stop() {
    std::vector<RecordedTakeInfo> results;
    if (running_.exchange(false, std::memory_order_acq_rel)) {
        if (worker_.joinable()) {
            worker_.join();
        }
        results.reserve(slots_.size());
        for (auto& slot : slots_) {
            slot->writer.close();
            RecordedTakeInfo info;
            info.trackIndex = slot->spec.trackIndex;
            info.wavPath = slot->spec.wavPath;
            info.channelCount = slot->spec.channelCount;
            info.timelineStartPos = startTimelinePos_;
            info.latencyCompensationSamples = latencyCompSamples_;
            info.framesWritten = slot->writer.framesWritten();
            info.droppedSamples = slot->droppedSamples.load(std::memory_order_acquire);
            results.push_back(std::move(info));
        }
    }
    return results;
}

size_t MultitrackRecorder::pushInputsRT(const dsp::AudioBuffer& liveInputs, BufferSize numFrames) noexcept {
    if (!running_.load(std::memory_order_acquire) || numFrames == 0) {
        return 0;
    }

    size_t totalDropped = 0;
    const ChannelCount availCh = liveInputs.channels();

    for (auto& slot : slots_) {
        const uint16_t chCount = slot->spec.channelCount;
        const size_t maxScratchFrames = slot->rtInterleaveScratch.size() / chCount;
        const BufferSize frames = static_cast<BufferSize>(std::min<size_t>(numFrames, maxScratchFrames));
        float* dst = slot->rtInterleaveScratch.data();

        if (chCount == 1) {
            const ChannelCount srcCh = slot->spec.inputChannelStart;
            if (srcCh < availCh) {
                const float* src = liveInputs.channelData(srcCh);
                for (BufferSize i = 0; i < frames; ++i) {
                    dst[i] = src[i];
                }
            } else {
                for (BufferSize i = 0; i < frames; ++i) {
                    dst[i] = 0.0f;
                }
            }
        } else {
            const ChannelCount chL = slot->spec.inputChannelStart;
            const ChannelCount chR = slot->spec.inputChannelStart + 1;
            const float* srcL = chL < availCh ? liveInputs.channelData(chL) : nullptr;
            const float* srcR = chR < availCh ? liveInputs.channelData(chR) : srcL;
            for (BufferSize i = 0; i < frames; ++i) {
                dst[static_cast<size_t>(i) * 2] = srcL ? srcL[i] : 0.0f;
                dst[static_cast<size_t>(i) * 2 + 1] = srcR ? srcR[i] : 0.0f;
            }
        }

        const size_t totalSamples = static_cast<size_t>(frames) * chCount;
        const size_t written = slot->ring.push(dst, totalSamples);
        const size_t dropped = totalSamples - written;
        if (dropped > 0) {
            slot->droppedSamples.fetch_add(dropped, std::memory_order_relaxed);
            totalDropped += dropped;
        }
    }

    return totalDropped;
}

uint64_t MultitrackRecorder::totalDroppedSamples() const noexcept {
    uint64_t total = 0;
    for (const auto& slot : slots_) {
        total += slot->droppedSamples.load(std::memory_order_acquire);
    }
    return total;
}

void MultitrackRecorder::workerLoop() {
    constexpr size_t kChunkFrames = 2048;
    std::vector<float> scratch(kChunkFrames * 2, 0.0f);

    auto drainAll = [&]() {
        bool didWork = false;
        for (auto& slot : slots_) {
            const uint16_t ch = slot->spec.channelCount;
            while (true) {
                const size_t avail = slot->ring.availableToRead();
                const size_t aligned = (avail / ch) * ch;
                if (aligned == 0) {
                    break;
                }
                const size_t toRead = std::min(aligned, scratch.size() - (scratch.size() % ch));
                const size_t got = slot->ring.pop(scratch.data(), toRead);
                if (got >= ch) {
                    slot->writer.writeInterleavedFloat(scratch.data(), got / ch);
                    didWork = true;
                } else {
                    break;
                }
            }
        }
        return didWork;
    };

    while (running_.load(std::memory_order_acquire)) {
        if (!drainAll()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    // Final drain after stop()
    drainAll();
}

} // namespace atlas::core
