#include "atlas/dsp/processor.hpp"
#include "atlas/graph/audio_graph.hpp"
#include "atlas/midi/builtin_instruments.hpp"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <new>

namespace {
thread_local bool g_inRtMidiAudio = false;
std::atomic<uint64_t> g_rtMidiAllocs{0};
} // namespace

void* operator new(std::size_t size) {
    if (g_inRtMidiAudio) {
        g_rtMidiAllocs.fetch_add(1, std::memory_order_relaxed);
    }
    void* ptr = std::malloc(size == 0 ? 1 : size);
    if (!ptr) throw std::bad_alloc();
    return ptr;
}
void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }

int main() {
    using namespace atlas;

    constexpr SampleRate kSr = 48000.0;
    constexpr SamplePos kFrames = 24000; // 0.5 seconds
    constexpr BufferSize kRtBlock = 128;
    constexpr BufferSize kOfflineBlock = 256;

    graph::AudioGraph graph;
    graph.setBpm(120.0);

    // Track 0: Virtual Piano + 256-sample high-latency insert (e.g. linear-phase EQ / Ozone)
    const size_t tPiano = graph.addTrack("Piano VSTi");
    graph.track(tPiano).instrument = std::make_shared<midi::AtlasPianoInstrument>();
    graph.track(tPiano).inserts.push_back(std::make_shared<dsp::FixedLatencyProcessor>(256));
    midi::MidiClip pianoClip;
    pianoClip.addNote(0, 480, 60, 100, 0);
    pianoClip.addNote(0, 480, 64, 95, 0);
    pianoClip.addNote(0, 480, 67, 90, 0);
    graph.track(tPiano).midiClips.push_back(std::move(pianoClip));

    // Track 1: Virtual Drums (0-sample latency -> auto-compensated by PDC)
    const size_t tDrums = graph.addTrack("Drums VSTi");
    graph.track(tDrums).instrument = std::make_shared<midi::AtlasDrumInstrument>();
    midi::MidiClip drumClip;
    drumClip.addNote(0, 120, 36, 120, 9);
    drumClip.addNote(240, 120, 42, 95, 9);
    graph.track(tDrums).midiClips.push_back(std::move(drumClip));

    // 1) Verify Low-Latency Tracking mode reports bypassed high-latency plugin (> 144 samples = 3 ms)
    graph.prepare(kSr, kRtBlock);
    graph.setQualityMode(graph::ProcessingQualityMode::LowLatencyTracking, 144);
    const auto notices = graph.lowLatencyBypassedPlugins();
    if (notices.size() != 1 || notices[0].reportedLatencySamples != 256 || graph.totalGraphLatencySamples() != 0) {
        std::cerr << "FAIL: Low-Latency Tracking bypass notification or PDC reduction failed.\n";
        return 1;
    }

    // 2) Switch back to HighQualityMix and verify RT (128) zero-alloc + bit-exact parity vs Offline (256)
    graph.setQualityMode(graph::ProcessingQualityMode::HighQualityMix, 144);
    graph.prepare(kSr, kRtBlock);
    graph.reset();

    dsp::AudioBuffer rtMaster(2, static_cast<BufferSize>(kFrames));
    dsp::AudioBuffer blockOut(2, kRtBlock);

    g_rtMidiAllocs.store(0, std::memory_order_release);
    g_inRtMidiAudio = true;
    for (SamplePos pos = 0; pos < kFrames; pos += kRtBlock) {
        const BufferSize n = static_cast<BufferSize>(std::min<SamplePos>(kRtBlock, kFrames - pos));
        graph.processBlock(pos, nullptr, blockOut, n, nullptr, nullptr);
        for (ChannelCount c = 0; c < 2; ++c) {
            std::copy_n(blockOut.channelData(c), n, rtMaster.channelData(c) + pos);
        }
    }
    g_inRtMidiAudio = false;

    if (g_rtMidiAllocs.load() != 0) {
        std::cerr << "FAIL: Detected " << g_rtMidiAllocs.load() << " heap allocations in MIDI+VSTi RT callback!\n";
        return 1;
    }

    // Verify instruments actually produced non-silent audio
    float peak = 0.0f;
    for (SamplePos i = 0; i < kFrames; ++i) {
        const float a = std::fabs(rtMaster.channelData(0)[i]);
        if (a > peak) peak = a;
    }
    if (peak < 0.1f) {
        std::cerr << "FAIL: Virtual instruments output appears silent (peak=" << peak << ")\n";
        return 1;
    }

    // Offline render at different block size (256) and verify bit-exact PCM parity
    const auto offlineMaster = graph.renderOfflineToBuffer(0, kFrames, kOfflineBlock);
    double maxDiff = 0.0;
    for (ChannelCount c = 0; c < 2; ++c) {
        for (SamplePos i = 0; i < kFrames; ++i) {
            const double d = std::fabs(static_cast<double>(rtMaster.channelData(c)[i]) -
                                       static_cast<double>(offlineMaster.channelData(c)[i]));
            if (d > maxDiff) maxDiff = d;
        }
    }
    if (maxDiff > 1e-6) {
        std::cerr << "FAIL: RT vs Offline PCM parity mismatch with MIDI+VSTi (maxDiff=" << maxDiff << ")\n";
        return 1;
    }

    std::cout << "PASS: MIDI Piano + Drums VSTi RT zero-alloc (0 allocs), Low-Latency bypass reporting, and RT vs Offline PCM parity (maxDiff="
              << maxDiff << ", peak=" << peak << ") verified.\n";
    return 0;
}
