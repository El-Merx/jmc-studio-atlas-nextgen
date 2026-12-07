// Standard audio import (HIGH-05): WAV/FLAC/MP3 via dr_libs (public domain / MIT-0), plus resampling.
#define DR_WAV_IMPLEMENTATION
#define DR_FLAC_IMPLEMENTATION
#define DR_MP3_IMPLEMENTATION
#include "dr_flac.h"
#include "dr_mp3.h"
#include "dr_wav.h"

#include "atlas/core/wav_reader.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace atlas::core {

namespace {
std::string lowerExt(const std::string& path) {
    const auto p = path.find_last_of('.');
    std::string e = (p == std::string::npos) ? "" : path.substr(p + 1);
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return e;
}

void deinterleave(const float* src, uint64_t frames, uint32_t channels, WavFileData& out) {
    out.channels = static_cast<uint16_t>(channels);
    out.samples.assign(channels, std::vector<float>(static_cast<size_t>(frames)));
    for (uint64_t i = 0; i < frames; ++i)
        for (uint32_t c = 0; c < channels; ++c) out.samples[c][static_cast<size_t>(i)] = src[i * channels + c];
}
} // namespace

void resamplePlanar(WavFileData& data, uint32_t targetRate) {
    if (targetRate == 0 || data.sampleRate == 0 || data.sampleRate == targetRate || data.samples.empty()) return;
    const double ratio = static_cast<double>(targetRate) / static_cast<double>(data.sampleRate);
    const size_t inFrames = data.samples[0].size();
    const size_t outFrames = static_cast<size_t>(std::llround(static_cast<double>(inFrames) * ratio));
    const double cutoff = std::min(1.0, ratio);          // lowpass when downsampling
    constexpr int kHalf = 16;                             // 32-tap windowed sinc
    constexpr double kPi = 3.14159265358979323846;
    for (auto& ch : data.samples) {
        std::vector<float> out(outFrames, 0.0f);
        for (size_t n = 0; n < outFrames; ++n) {
            const double pos = static_cast<double>(n) / ratio;
            const long base = static_cast<long>(std::floor(pos));
            double acc = 0.0;
            for (int k = -kHalf + 1; k <= kHalf; ++k) {
                const long idx = base + k;
                if (idx < 0 || idx >= static_cast<long>(inFrames)) continue;
                const double x = pos - static_cast<double>(idx);
                const double a = x * cutoff;
                const double sinc = (std::fabs(a) < 1e-12) ? 1.0 : std::sin(kPi * a) / (kPi * a);
                const double w = 0.5 * (1.0 + std::cos(kPi * x / kHalf)); // Hann
                acc += ch[static_cast<size_t>(idx)] * sinc * cutoff * w;
            }
            out[n] = static_cast<float>(acc);
        }
        ch.swap(out);
    }
    data.sampleRate = targetRate;
}

bool readAudioFile(const std::string& path, WavFileData& out, uint32_t targetSampleRate) {
    const std::string ext = lowerExt(path);
    bool ok = false;
    if (ext == "wav" || ext == "wave" || ext == "bwf") {
        unsigned ch = 0, sr = 0; drwav_uint64 frames = 0;
        float* d = drwav_open_file_and_read_pcm_frames_f32(path.c_str(), &ch, &sr, &frames, nullptr);
        if (d && ch > 0) { out.sampleRate = sr; deinterleave(d, frames, ch, out); ok = true; }
        if (d) drwav_free(d, nullptr);
    } else if (ext == "flac") {
        unsigned ch = 0, sr = 0; drflac_uint64 frames = 0;
        float* d = drflac_open_file_and_read_pcm_frames_f32(path.c_str(), &ch, &sr, &frames, nullptr);
        if (d && ch > 0) { out.sampleRate = sr; deinterleave(d, frames, ch, out); ok = true; }
        if (d) drflac_free(d, nullptr);
    } else if (ext == "mp3") {
        drmp3_config cfg{}; drmp3_uint64 frames = 0;
        float* d = drmp3_open_file_and_read_pcm_frames_f32(path.c_str(), &cfg, &frames, nullptr);
        if (d && cfg.channels > 0) { out.sampleRate = cfg.sampleRate; deinterleave(d, frames, cfg.channels, out); ok = true; }
        if (d) drmp3_free(d, nullptr);
    }
    if (!ok || out.samples.empty()) return false;
    resamplePlanar(out, targetSampleRate);
    return true;
}

bool importAudioFileAsClip(const std::string& path, SamplePos timelineStart, uint32_t targetSampleRate,
                           graph::AudioClip& outClip) {
    WavFileData d;
    if (!readAudioFile(path, d, targetSampleRate)) return false;
    outClip.timelineStart = timelineStart;
    outClip.channels = d.channels;
    outClip.sourceFilePath = path;
    outClip.samples = std::move(d.samples);
    return true;
}

struct WavStreamReader::Impl {
    drwav wav{};
    bool open{false};
};
WavStreamReader::WavStreamReader() : impl_(new Impl) {}
WavStreamReader::~WavStreamReader() {
    if (impl_->open) drwav_uninit(&impl_->wav);
    delete impl_;
}
bool WavStreamReader::open(const std::string& path) {
    if (impl_->open) { drwav_uninit(&impl_->wav); impl_->open = false; }
    impl_->open = drwav_init_file(&impl_->wav, path.c_str(), nullptr) != 0;
    return impl_->open;
}
uint32_t WavStreamReader::sampleRate() const noexcept { return impl_->open ? impl_->wav.sampleRate : 0; }
uint32_t WavStreamReader::channels() const noexcept { return impl_->open ? impl_->wav.channels : 0; }
uint64_t WavStreamReader::totalFrames() const noexcept { return impl_->open ? impl_->wav.totalPCMFrameCount : 0; }
size_t WavStreamReader::read(float* out, size_t frames) {
    if (!impl_->open) return 0;
    return static_cast<size_t>(drwav_read_pcm_frames_f32(&impl_->wav, frames, out));
}

} // namespace atlas::core
