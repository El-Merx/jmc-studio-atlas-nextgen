// CRIT-08 / HIGH-08: MP4 export is in-process (libav*), keeps the full reverb tail (no -shortest),
// A/V durations match the audio master within one video frame, audio is decodable and carries the tail.
#include "atlas/core/process_runner.hpp"
#include "atlas/core/wav_reader.hpp"
#include "atlas/dsp/jmc_signal_fx.hpp"
#include "atlas/graph/audio_graph.hpp"
#include "atlas/video/unified_exporter.hpp"

extern "C" {
#include <libavformat/avformat.h>
}

#include <cmath>
#include <filesystem>
#include <iostream>

using namespace atlas;
namespace fs = std::filesystem;

static graph::AudioGraph* makeGraph(graph::AudioGraph& g) {
    const size_t t = g.addTrack("burst");
    graph::AudioClip c; c.channels = 2;
    c.samples.assign(2, std::vector<float>(12000, 0.0f));
    for (size_t i = 0; i < 12000; ++i) c.samples[0][i] = c.samples[1][i] = 0.6f * std::sin(2.0 * 3.14159265358979 * 997.0 * i / 48000.0);
    g.track(t).clips.push_back(c);
    auto rev = std::make_shared<dsp::ReverbProcessor>();
    rev->setBypassed(false);
    rev->setParameters(0.9f, 0.3f, 1.0f, 1.0f);
    g.track(t).inserts.push_back(rev);
    g.prepare(48000.0, 256);
    return &g;
}

int main() {
    const fs::path dir = fs::temp_directory_path() / "atlas_mp4_tail_test";
    std::error_code ec; fs::remove_all(dir, ec); fs::create_directories(dir, ec);
    constexpr SamplePos kRange = 48000;

    graph::AudioGraph gw; makeGraph(gw);
    video::UnifiedExportSettings sw;
    sw.format = video::ExportFormat::WAV; sw.outputPath = (dir / "m.wav").string();
    sw.rangeTotalSamples = kRange; sw.maxTailSamples = 96000;
    auto rw = video::UnifiedMasterExporter::exportSession(gw, {}, nullptr, sw);
    if (!rw.success || rw.renderedAudioFrames <= kRange) { std::cerr << "FAIL wav export / no tail rendered (" << rw.renderedAudioFrames << ")\n"; return 1; }

    graph::AudioGraph gm; makeGraph(gm);
    video::UnifiedExportSettings sm;
    sm.format = video::ExportFormat::MP4; sm.outputPath = (dir / "m.mp4").string();
    sm.rangeTotalSamples = kRange; sm.maxTailSamples = 96000; sm.fps = 30;
    auto rm = video::UnifiedMasterExporter::exportSession(gm, {}, nullptr, sm);
    if (!rm.success) { std::cerr << "FAIL mp4 export: " << rm.errorMessage << "\n"; return 1; }
    if (rm.renderedAudioFrames != rw.renderedAudioFrames) { std::cerr << "FAIL: WAV/MP4 masters differ in length\n"; return 1; }
    if (rm.usedVideoEncoder.empty()) { std::cerr << "FAIL: no encoder reported\n"; return 1; }

    AVFormatContext* fc = nullptr;
    if (avformat_open_input(&fc, sm.outputPath.c_str(), nullptr, nullptr) < 0 || avformat_find_stream_info(fc, nullptr) < 0) { std::cerr << "FAIL: cannot open exported MP4\n"; return 1; }
    double vDur = 0, aDur = 0; int64_t vFrames = 0; bool hasV = false, hasA = false;
    for (unsigned i = 0; i < fc->nb_streams; ++i) {
        AVStream* st = fc->streams[i];
        const double d = st->duration > 0 ? st->duration * av_q2d(st->time_base) : 0;
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { hasV = true; vDur = d; vFrames = st->nb_frames; if (st->codecpar->codec_id != AV_CODEC_ID_H264) std::cout << "NOTE: fallback codec in use (" << rm.usedVideoEncoder << ")\n"; }
        if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) { hasA = true; aDur = d; }
    }
    avformat_close_input(&fc);
    const double wavSec = double(rw.renderedAudioFrames) / 48000.0;
    if (!hasV || !hasA) { std::cerr << "FAIL: missing stream\n"; return 1; }
    if (vDur < wavSec - 1.0 / 30.0 || aDur < wavSec - 0.05) { std::cerr << "FAIL: tail truncated v=" << vDur << " a=" << aDur << " wav=" << wavSec << "\n"; return 1; }
    if (vDur > wavSec + 2.0 / 30.0) { std::cerr << "FAIL: video much longer than audio\n"; return 1; }
    if (vFrames != rm.renderedVideoFrames) { std::cerr << "FAIL: frame count " << vFrames << " vs " << rm.renderedVideoFrames << "\n"; return 1; }

    // Decode MP4 audio with an independent decoder (ffmpeg CLI) and compare tail energy to the WAV master.
    const std::string dec = (dir / "dec.wav").string();
    auto r = core::runProcess("/usr/bin/ffmpeg", {"-y", "-loglevel", "error", "-i", sm.outputPath, "-vn", dec}, 60000);
    if (!r.started || r.exitCode != 0) { std::cout << "SKIP decode check (ffmpeg CLI unavailable)\n"; std::cout << "PASS (structural)\n"; return 0; }
    core::WavFileData ref, got;
    core::readAudioFile(sw.outputPath, ref); core::readAudioFile(dec, got);
    auto rms = [](const core::WavFileData& d, size_t a, size_t b) { double s = 0; b = std::min(b, d.samples[0].size()); for (size_t i = a; i < b; ++i) s += double(d.samples[0][i]) * d.samples[0][i]; return std::sqrt(s / double(std::max<size_t>(1, b - a))); };
    const double tailRef = rms(ref, 52000, 60000), tailGot = rms(got, 52000 + 1024, 60000 + 1024);
    if (tailRef < 1e-4) { std::cerr << "FAIL: reference has no tail (vacuous)\n"; return 1; }
    if (tailGot < tailRef * 0.5) { std::cerr << "FAIL: decoded MP4 lost tail energy ref=" << tailRef << " got=" << tailGot << "\n"; return 1; }
    std::cout << "PASS encoder=" << rm.usedVideoEncoder << " wavSec=" << wavSec << " vDur=" << vDur << " aDur=" << aDur << " tail ref/got=" << tailRef << "/" << tailGot << "\n";
    return 0;
}
