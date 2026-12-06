#pragma once

#include <cstdint>
#include <fstream>
#include <string>

namespace atlas::core {

/// Non-RT IEEE 32-bit float WAV file writer.
/// Used by background DiskRecorder and OfflineMasterRenderer.
class WavWriter {
public:
    WavWriter() = default;
    ~WavWriter();

    WavWriter(const WavWriter&) = delete;
    WavWriter& operator=(const WavWriter&) = delete;

    bool open(const std::string& path, uint32_t sampleRate, uint16_t channels);
    bool writeInterleavedFloat(const float* samples, size_t frameCount);
    bool close();

    [[nodiscard]] bool isOpen() const noexcept { return file_.is_open(); }
    [[nodiscard]] uint64_t framesWritten() const noexcept { return framesWritten_; }

private:
    std::ofstream file_;
    uint32_t sampleRate_{48000};
    uint16_t channels_{2};
    uint64_t framesWritten_{0};
};

} // namespace atlas::core
