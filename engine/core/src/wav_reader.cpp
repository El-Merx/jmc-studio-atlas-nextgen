#include "atlas/core/wav_reader.hpp"

#include <cstring>
#include <fstream>

namespace atlas::core {

namespace {
template <typename T>
bool readLE(std::ifstream& in, T& out) {
    in.read(reinterpret_cast<char*>(&out), sizeof(T));
    return in.good();
}
} // namespace

static bool readWavFloatNative(const std::string& path, WavFileData& outData) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }

    char riff[4]{};
    uint32_t riffSize = 0;
    char wave[4]{};
    if (!in.read(riff, 4) || !readLE(in, riffSize) || !in.read(wave, 4)) {
        return false;
    }
    if (std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(wave, "WAVE", 4) != 0) {
        return false;
    }

    uint16_t audioFormat = 0;
    uint16_t channels = 0;
    uint32_t sampleRate = 0;
    uint16_t bitsPerSample = 0;
    bool foundFmt = false;
    bool foundData = false;
    std::vector<float> interleaved;

    while (in.good() && !foundData) {
        char chunkId[4]{};
        uint32_t chunkSize = 0;
        if (!in.read(chunkId, 4) || !readLE(in, chunkSize)) {
            break;
        }
        if (std::memcmp(chunkId, "fmt ", 4) == 0) {
            uint32_t byteRate = 0;
            uint16_t blockAlign = 0;
            if (!readLE(in, audioFormat) || !readLE(in, channels) || !readLE(in, sampleRate) ||
                !readLE(in, byteRate) || !readLE(in, blockAlign) || !readLE(in, bitsPerSample)) {
                return false;
            }
            if (chunkSize > 16) {
                in.seekg(static_cast<std::streamoff>(chunkSize - 16), std::ios::cur);
            }
            foundFmt = true;
        } else if (std::memcmp(chunkId, "data", 4) == 0) {
            if (!foundFmt || (audioFormat != 3 && audioFormat != 0xFFFE) || bitsPerSample != 32 || channels == 0) {
                return false;
            }
            const size_t totalFloats = chunkSize / sizeof(float);
            interleaved.resize(totalFloats);
            in.read(reinterpret_cast<char*>(interleaved.data()), static_cast<std::streamsize>(chunkSize));
            foundData = true;
        } else {
            const uint32_t padded = chunkSize + (chunkSize & 1u);
            in.seekg(static_cast<std::streamoff>(padded), std::ios::cur);
        }
    }

    if (!foundFmt || !foundData) {
        return false;
    }

    const size_t frames = interleaved.size() / channels;
    outData.sampleRate = sampleRate;
    outData.channels = channels;
    outData.samples.assign(channels, std::vector<float>(frames, 0.0f));
    for (size_t i = 0; i < frames; ++i) {
        for (uint16_t c = 0; c < channels; ++c) {
            outData.samples[c][i] = interleaved[i * channels + c];
        }
    }
    return true;
}

bool readWavFloat(const std::string& path, WavFileData& outData) {
    // Fast path: IEEE-float WAV written by ATLAS. Anything else (PCM16/24/32, extensible) -> dr_wav.
    if (readWavFloatNative(path, outData)) return true;
    return readAudioFile(path, outData, 0);
}

bool loadRecordedTakeAsClip(const std::string& wavPath,
                            SamplePos timelineStartPos,
                            uint32_t latencyCompSamples,
                            graph::AudioClip& outClip) {
    WavFileData data;
    if (!readWavFloat(wavPath, data) || data.samples.empty()) {
        return false;
    }

    const size_t totalFrames = data.samples[0].size();
    const size_t trim = latencyCompSamples < totalFrames ? latencyCompSamples : totalFrames;
    const size_t keptFrames = totalFrames - trim;

    outClip.timelineStart = timelineStartPos;
    outClip.channels = data.channels;
    outClip.sourceFilePath = wavPath;
    outClip.sourceOffsetFrames = static_cast<SamplePos>(trim);
    outClip.samples.assign(data.channels, std::vector<float>(keptFrames, 0.0f));
    for (uint16_t c = 0; c < data.channels; ++c) {
        if (keptFrames > 0) {
            std::copy(data.samples[c].begin() + static_cast<std::ptrdiff_t>(trim),
                      data.samples[c].end(),
                      outClip.samples[c].begin());
        }
    }
    return true;
}

} // namespace atlas::core
