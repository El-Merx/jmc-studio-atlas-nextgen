#pragma once

#include "atlas/core/types.hpp"
#include "atlas/dsp/audio_buffer.hpp"
#include <algorithm>
#include <cstring>
#include <vector>

namespace atlas::dsp {

/// Preallocated multi-channel sample-exact circular delay line.
/// Used for Plugin Delay Compensation (PDC) with zero RT allocations.
class DelayLine {
public:
    void prepare(ChannelCount channels, uint32_t maxDelaySamples) {
        channels_ = channels;
        capacity_ = maxDelaySamples + 1;
        buffers_.assign(channels, std::vector<float>(capacity_, 0.0f));
        writePos_ = 0;
        delaySamples_ = 0;
    }

    void reset() noexcept {
        for (auto& ch : buffers_) {
            std::fill(ch.begin(), ch.end(), 0.0f);
        }
        writePos_ = 0;
    }

    void setDelaySamples(uint32_t delaySamples) noexcept {
        if (capacity_ == 0) {
            delaySamples_ = 0;
            return;
        }
        delaySamples_ = std::min(delaySamples, capacity_ - 1);
    }

    [[nodiscard]] uint32_t delaySamples() const noexcept { return delaySamples_; }

    /// In-place RT-safe delay processing.
    void process(AudioBuffer& buffer, BufferSize numFrames) noexcept {
        if (delaySamples_ == 0 || capacity_ == 0) {
            return;
        }
        const ChannelCount chCount = std::min(channels_, buffer.channels());
        uint32_t wp = writePos_;
        for (BufferSize i = 0; i < numFrames; ++i) {
            const uint32_t rp = (wp + capacity_ - delaySamples_) % capacity_;
            for (ChannelCount c = 0; c < chCount; ++c) {
                float* chData = buffer.channelData(c);
                const float inSample = chData[i];
                const float outSample = buffers_[c][rp];
                buffers_[c][wp] = inSample;
                chData[i] = outSample;
            }
            wp = (wp + 1) % capacity_;
        }
        writePos_ = wp;
    }

private:
    ChannelCount channels_{0};
    uint32_t capacity_{0};
    uint32_t writePos_{0};
    uint32_t delaySamples_{0};
    std::vector<std::vector<float>> buffers_;
};

} // namespace atlas::dsp
