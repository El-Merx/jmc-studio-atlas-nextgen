// HIGH-05: PCM16/PCM24/float32 WAV, FLAC and MP3 import + sample-rate conversion.
#include "atlas/core/process_runner.hpp"
#include "atlas/core/wav_reader.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

using namespace atlas;
static constexpr double kPi = 3.14159265358979323846;

static void put32(std::ofstream& o, uint32_t v) { o.write(reinterpret_cast<char*>(&v), 4); }
static void put16(std::ofstream& o, uint16_t v) { o.write(reinterpret_cast<char*>(&v), 2); }

static void writePcm(const std::string& path, int bits, uint32_t sr, const std::vector<float>& mono) {
    std::ofstream o(path, std::ios::binary);
    const uint32_t bytes = bits / 8;
    o.write("RIFF", 4); put32(o, 36 + static_cast<uint32_t>(mono.size()) * bytes); o.write("WAVEfmt ", 8);
    put32(o, 16); put16(o, 1); put16(o, 1); put32(o, sr); put32(o, sr * bytes); put16(o, bytes); put16(o, bits);
    o.write("data", 4); put32(o, static_cast<uint32_t>(mono.size()) * bytes);
    for (float f : mono) {
        const double mx = (bits == 16) ? 32767.0 : 8388607.0;
        const int32_t v = static_cast<int32_t>(std::lround(f * mx));
        o.write(reinterpret_cast<const char*>(&v), bytes);
    }
}

static double rmsOf(const std::vector<float>& v, size_t a, size_t b) {
    double s = 0; for (size_t i = a; i < b; ++i) s += double(v[i]) * v[i];
    return std::sqrt(s / double(b - a));
}

int main() {
    const std::string dir = std::filesystem::temp_directory_path().string();
    std::vector<float> sine(48000);
    for (size_t i = 0; i < sine.size(); ++i) sine[i] = 0.5f * std::sin(2 * kPi * 1000.0 * i / 48000.0);

    for (int bits : {16, 24}) {
        const std::string p = dir + "/atlas_imp_pcm" + std::to_string(bits) + ".wav";
        writePcm(p, bits, 48000, sine);
        core::WavFileData d;
        if (!core::readAudioFile(p, d) || d.sampleRate != 48000 || d.samples[0].size() != sine.size()) { std::cerr << "FAIL pcm" << bits << "\n"; return 1; }
        double maxErr = 0; for (size_t i = 0; i < sine.size(); ++i) maxErr = std::max(maxErr, double(std::fabs(d.samples[0][i] - sine[i])));
        if (maxErr > (bits == 16 ? 1e-4 : 1e-6)) { std::cerr << "FAIL pcm" << bits << " err " << maxErr << "\n"; return 1; }
        core::WavFileData d2;   // readWavFloat must now accept PCM too (previously rejected)
        if (!core::readWavFloat(p, d2)) { std::cerr << "FAIL readWavFloat PCM" << bits << "\n"; return 1; }
    }

    // Resample 44.1k -> 48k keeps level and duration.
    {
        std::vector<float> s441(44100);
        for (size_t i = 0; i < s441.size(); ++i) s441[i] = 0.5f * std::sin(2 * kPi * 1000.0 * i / 44100.0);
        writePcm(dir + "/atlas_imp_441.wav", 24, 44100, s441);
        core::WavFileData d;
        if (!core::readAudioFile(dir + "/atlas_imp_441.wav", d, 48000) || d.sampleRate != 48000 || std::abs(int(d.samples[0].size()) - 48000) > 1) { std::cerr << "FAIL resample dims\n"; return 1; }
        const double r = rmsOf(d.samples[0], 2000, 46000);
        if (std::fabs(r - 0.5 / std::sqrt(2.0)) > 0.005) { std::cerr << "FAIL resample level " << r << "\n"; return 1; }
    }

    // FLAC / MP3 via ffmpeg CLI as an independent encoder (only the test uses the CLI).
    int checked = 0;
    for (const char* ext : {"flac", "mp3"}) {
        const std::string out = dir + std::string("/atlas_imp_x.") + ext;
        auto r = core::runProcess("/usr/bin/ffmpeg", {"-y", "-loglevel", "error", "-i", dir + "/atlas_imp_pcm16.wav", out}, 20000);
        if (!r.started || r.exitCode != 0) { std::cout << "SKIP " << ext << " (no ffmpeg encoder available)\n"; continue; }
        core::WavFileData d;
        if (!core::readAudioFile(out, d) || d.samples.empty() || d.samples[0].size() < 40000) { std::cerr << "FAIL " << ext << " decode\n"; return 1; }
        const double rr = rmsOf(d.samples[0], 5000, 40000);
        if (std::fabs(rr - 0.5 / std::sqrt(2.0)) > 0.02) { std::cerr << "FAIL " << ext << " level " << rr << "\n"; return 1; }
        ++checked;
    }
    std::cout << "PASS (flac/mp3 verified: " << checked << "/2)\n";
    return 0;
}
