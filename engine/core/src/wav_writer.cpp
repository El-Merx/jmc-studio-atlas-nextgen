#include "atlas/core/wav_writer.hpp"

#include <cstring>

namespace atlas::core {

namespace {
template <typename T>
void writeLE(std::ofstream& out, T value) {
    out.write(reinterpret_cast<const char*>(&value), sizeof(T));
}
} // namespace

WavWriter::~WavWriter() {
    close();
}

bool WavWriter::open(const std::string& path, uint32_t sampleRate, uint16_t channels) {
    close();
    if (sampleRate == 0 || channels == 0) {
        return false;
    }

    file_.open(path, std::ios::binary | std::ios::trunc);
    if (!file_.is_open()) {
        return false;
    }

    sampleRate_ = sampleRate;
    channels_ = channels;
    framesWritten_ = 0;

    // Reserve 44-byte RIFF/WAVE header (IEEE float format = 3)
    const uint16_t audioFormat = 3; // WAVE_FORMAT_IEEE_FLOAT
    const uint16_t bitsPerSample = 32;
    const uint16_t blockAlign = static_cast<uint16_t>(channels * (bitsPerSample / 8));
    const uint32_t byteRate = sampleRate * blockAlign;
    const uint32_t placeholderSize = 0;

    file_.write("RIFF", 4);
    writeLE<uint32_t>(file_, placeholderSize);
    file_.write("WAVE", 4);

    file_.write("fmt ", 4);
    writeLE<uint32_t>(file_, 16u);
    writeLE<uint16_t>(file_, audioFormat);
    writeLE<uint16_t>(file_, channels);
    writeLE<uint32_t>(file_, sampleRate);
    writeLE<uint32_t>(file_, byteRate);
    writeLE<uint16_t>(file_, blockAlign);
    writeLE<uint16_t>(file_, bitsPerSample);

    file_.write("data", 4);
    writeLE<uint32_t>(file_, placeholderSize);

    return file_.good();
}

bool WavWriter::writeInterleavedFloat(const float* samples, size_t frameCount) {
    if (!file_.is_open() || samples == nullptr || frameCount == 0) {
        return false;
    }
    const size_t totalSamples = frameCount * channels_;
    file_.write(reinterpret_cast<const char*>(samples),
                static_cast<std::streamsize>(totalSamples * sizeof(float)));
    if (!file_.good()) {
        return false;
    }
    framesWritten_ += frameCount;
    return true;
}

bool WavWriter::close() {
    if (!file_.is_open()) {
        return true;
    }

    const uint64_t dataBytes64 = framesWritten_ * channels_ * sizeof(float);
    const uint32_t dataBytes = dataBytes64 > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(dataBytes64);
    const uint32_t riffSize = 36u + dataBytes;

    file_.seekp(4, std::ios::beg);
    writeLE<uint32_t>(file_, riffSize);

    file_.seekp(40, std::ios::beg);
    writeLE<uint32_t>(file_, dataBytes);

    file_.flush();
    file_.close();
    return true;
}

} // namespace atlas::core
