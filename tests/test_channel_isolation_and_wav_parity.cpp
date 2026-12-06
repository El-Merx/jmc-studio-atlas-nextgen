#include "atlas/core/multitrack_recorder.hpp"
#include "atlas/core/wav_reader.hpp"
#include "atlas/dsp/audio_buffer.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

int main() {
    using namespace atlas;

    // Verify 10-channel isolation (matching UMC1820's 10 active ASIO inputs):
    // Inject a unique sine tone ONLY on channel 3 (0-based), silence on all other 9 channels.
    // Record all 10 tracks simultaneously to independent WAV files, read them back,
    // verify 0.0000 crosstalk on all 9 silent channels, and verify bit-exact master WAV parity.
    constexpr SampleRate kSr = 48000.0;
    constexpr BufferSize kBlock = 256;
    constexpr SamplePos kTotalFrames = 8192;
    constexpr ChannelCount kNumChannels = 10;
    constexpr ChannelCount kActiveChannel = 3;

    core::MultitrackRecorder recorder(48000 * 2);
    std::vector<core::ArmedTrackSpec> armed;
    for (ChannelCount ch = 0; ch < kNumChannels; ++ch) {
        core::ArmedTrackSpec spec;
        spec.trackIndex = ch;
        spec.wavPath = "test_iso_ch" + std::to_string(ch) + ".wav";
        spec.inputChannelStart = ch;
        spec.channelCount = 1;
        armed.push_back(spec);
    }

    if (!recorder.start(armed, static_cast<uint32_t>(kSr), 0, 0)) {
        std::cerr << "FAIL: Could not start 10-channel isolation recorder.\n";
        return 1;
    }

    dsp::AudioBuffer inBuf(kNumChannels, kBlock);
    constexpr double kTwoPi = 6.28318530717958647692;
    for (SamplePos pos = 0; pos < kTotalFrames; pos += kBlock) {
        inBuf.clear(kBlock);
        float* active = inBuf.channelData(kActiveChannel);
        for (BufferSize i = 0; i < kBlock; ++i) {
            active[i] = 0.5f * static_cast<float>(std::sin(kTwoPi * 1000.0 * static_cast<double>(pos + i) / kSr));
        }
        recorder.pushInputsRT(inBuf, kBlock);
    }

    const auto takes = recorder.stop();
    if (takes.size() != kNumChannels) {
        std::cerr << "FAIL: Expected " << kNumChannels << " takes.\n";
        return 1;
    }

    graph::AudioGraph offlineGraph;
    for (ChannelCount ch = 0; ch < kNumChannels; ++ch) {
        core::WavFileData data;
        if (!core::readWavFloat(takes[ch].wavPath, data) || data.samples.empty()) {
            std::cerr << "FAIL: Could not read back WAV for channel " << ch << "\n";
            return 1;
        }
        float peak = 0.0f;
        for (float s : data.samples[0]) {
            const float a = std::fabs(s);
            if (a > peak) peak = a;
        }
        if (ch == kActiveChannel) {
            if (peak < 0.45f) {
                std::cerr << "FAIL: Active channel " << ch << " peak too low: " << peak << "\n";
                return 1;
            }
        } else {
            if (peak != 0.0f) {
                std::cerr << "FAIL: Crosstalk detected on silent channel " << ch << " peak=" << peak << "\n";
                return 1;
            }
        }

        graph::AudioClip clip;
        core::loadRecordedTakeAsClip(takes[ch].wavPath, 0, 0, clip);
        const size_t tid = offlineGraph.addTrack("Ch " + std::to_string(ch));
        offlineGraph.track(tid).clips.push_back(std::move(clip));
    }

    offlineGraph.prepare(kSr, kBlock);
    const std::string masterWavPath = "test_iso_master.wav";
    const auto memMaster = offlineGraph.renderOfflineToBuffer(0, kTotalFrames, kBlock);
    const bool okWav = offlineGraph.renderOfflineToWav(masterWavPath, 0, kTotalFrames, kBlock);

    core::WavFileData diskMaster;
    const bool okRead = okWav && core::readWavFloat(masterWavPath, diskMaster);

    double maxDiff = 0.0;
    if (okRead && diskMaster.samples.size() >= 2) {
        for (size_t c = 0; c < 2; ++c) {
            for (SamplePos i = 0; i < kTotalFrames; ++i) {
                const double d = std::fabs(static_cast<double>(memMaster.channelData(static_cast<ChannelCount>(c))[i]) -
                                           static_cast<double>(diskMaster.samples[c][static_cast<size_t>(i)]));
                if (d > maxDiff) maxDiff = d;
            }
        }
    }

    // Cleanup
    for (const auto& t : takes) std::remove(t.wavPath.c_str());
    std::remove(masterWavPath.c_str());

    if (!okRead || maxDiff != 0.0) {
        std::cerr << "FAIL: Master WAV readback parity failed (maxDiff=" << maxDiff << ")\n";
        return 1;
    }

    std::cout << "PASS: 10-channel isolation (0.0 crosstalk) + WAV readback + bit-exact Master parity verified.\n";
    return 0;
}
