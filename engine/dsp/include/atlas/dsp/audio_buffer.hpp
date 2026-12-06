#pragma once

#include "atlas/core/types.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace atlas::dsp {

/// Preallocated planar (non-interleaved) float audio buffer.
/// Zero allocations after resize().
class AudioBuffer {
public:
    AudioBuffer() = default;

    AudioBuffer(ChannelCount channels, BufferSize maxFrames) {
        allocate(channels, maxFrames);
    }

    void allocate(ChannelCount channels, BufferSize maxFrames) {
        channels_ = channels;
        maxFrames_ = maxFrames;
        storage_.assign(static_cast<size_t>(channels) * maxFrames, 0.0f);
        channelPtrs_.resize(channels);
        for (ChannelCount c = 0; c < channels; ++c) {
            channelPtrs_[c] = storage_.data() + static_cast<size_t>(c) * maxFrames;
        }
    }

    void clear(BufferSize numFrames) noexcept {
        const BufferSize n = std::min(numFrames, maxFrames_);
        for (ChannelCount c = 0; c < channels_; ++c) {
            std::memset(channelPtrs_[c], 0, n * sizeof(float));
        }
    }

    void addFrom(const AudioBuffer& src, BufferSize numFrames, float gain = 1.0f) noexcept {
        const ChannelCount ch = std::min(channels_, src.channels_);
        const BufferSize n = std::min({numFrames, maxFrames_, src.maxFrames_});
        for (ChannelCount c = 0; c < ch; ++c) {
            float* dst = channelPtrs_[c];
            const float* in = src.channelPtrs_[c];
            for (BufferSize i = 0; i < n; ++i) {
                dst[i] += in[i] * gain;
            }
        }
    }

    [[nodiscard]] float* channelData(ChannelCount ch) noexcept { return channelPtrs_[ch]; }
    [[nodiscard]] const float* channelData(ChannelCount ch) const noexcept { return channelPtrs_[ch]; }
    [[nodiscard]] float** rawChannelPointers() noexcept { return channelPtrs_.data(); }

    [[nodiscard]] ChannelCount channels() const noexcept { return channels_; }
    [[nodiscard]] BufferSize maxFrames() const noexcept { return maxFrames_; }

    [[nodiscard]] float peakAmplitude(ChannelCount ch, BufferSize numFrames, uint64_t& clippedOut) const noexcept {
        if (ch >= channels_) {
            return 0.0f;
        }
        const float* ptr = channelPtrs_[ch];
        const BufferSize n = std::min(numFrames, maxFrames_);
        float peak = 0.0f;
        for (BufferSize i = 0; i < n; ++i) {
            const float a = std::fabs(ptr[i]);
            if (a > peak) {
                peak = a;
            }
            if (a > 1.0f) {
                ++clippedOut;
            }
        }
        return peak;
    }

private:
    ChannelCount channels_{0};
    BufferSize maxFrames_{0};
    std::vector<float> storage_;
    std::vector<float*> channelPtrs_;
};

} // namespace atlas::dsp
