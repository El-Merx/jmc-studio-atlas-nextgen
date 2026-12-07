#include "atlas/video/unified_exporter.hpp"
#include "atlas/video/video_capture_and_gpu.hpp"
#include "atlas/video/video_file_decoder.hpp"
#include "atlas/video/av_mp4_writer.hpp"
#include "atlas/core/wav_reader.hpp"
#include <cmath>

#include <cstdio>
#ifndef _WIN32
#include <csignal>
#endif
#include <filesystem>

namespace fs = std::filesystem;

namespace atlas::video {

UnifiedExportResult UnifiedMasterExporter::exportSession(graph::AudioGraph& audioGraph,
                                                         const std::vector<VideoClipTrack>& videoClips,
                                                         const VideoFrameProvider& frameProvider,
                                                         const UnifiedExportSettings& settings) {
    UnifiedExportResult res;

    if (settings.outputPath.empty() || settings.rangeTotalSamples <= 0) {
        res.errorMessage = "Invalid export settings (empty outputPath or non-positive range).";
        return res;
    }

    // -----------------------------------------------------------------------
    // STEP 1 (CRITICAL): Generate the complete Audio Master FIRST via AudioGraph
    // -----------------------------------------------------------------------
    const std::string masterWavPath = (settings.format == ExportFormat::WAV)
                                          ? settings.outputPath
                                          : (settings.outputPath + ".atlas_master_tmp.wav");

    const SamplePos actualFrames = audioGraph.renderOfflineToWavFrames(
        masterWavPath, settings.rangeStartSample, settings.rangeTotalSamples, settings.audioBlockSize,
        settings.maxTailSamples, settings.realTimeBounce);
    if (actualFrames < 0) {
        res.errorMessage = "AudioGraph offline render failed for: " + masterWavPath +
                           " (check that the destination folder is writable)";
        return res;
    }

    res.masterAudioWavPath = masterWavPath;
    res.renderedAudioFrames = actualFrames;  // includes the effect tail actually rendered

    if (settings.format == ExportFormat::WAV) {
        res.success = true;
        res.finalOutputPath = masterWavPath;
        return res;
    }

    // -----------------------------------------------------------------------
    // STEP 2: in-process libavformat/libavcodec muxing. Video length is derived from the ACTUAL audio
    // frames (tail included), so reverb/delay tails are never truncated (no -shortest).
    // -----------------------------------------------------------------------
    VideoCompositor compositor;
    compositor.setCanvas(settings.aspect, settings.layout, PreviewQuality::Full);
    const uint32_t outW = compositor.outputWidth();
    const uint32_t outH = compositor.outputHeight();
    const uint32_t fps = (settings.fps == 60) ? 60u : 30u;
    const double sr = audioGraph.sampleRate() > 0.0 ? audioGraph.sampleRate() : 48000.0;
    const double startSec = static_cast<double>(settings.rangeStartSample) / sr;
    const uint64_t totalVideoFrames = std::max<uint64_t>(
        1u, static_cast<uint64_t>(std::ceil(static_cast<double>(actualFrames) * fps / sr)));

    core::WavStreamReader wavIn;
    AvMp4Writer writer;
    AvMp4Config cfg;
    cfg.path = settings.outputPath;
    cfg.width = outW; cfg.height = outH; cfg.fps = fps;
    cfg.sampleRate = static_cast<uint32_t>(sr);
    cfg.audioChannels = 2;
    cfg.videoBitrate = settings.videoBitrate;
    cfg.preferredEncoder = settings.preferredEncoder;
    std::error_code ec;
    if (!wavIn.open(masterWavPath) || !writer.open(cfg)) {
        res.errorMessage = "MP4 export setup failed: " + (writer.lastError().empty() ? std::string("cannot read master WAV") : writer.lastError());
        fs::remove(masterWavPath, ec);
        return res;
    }

    VideoFrameRGBA composed;
    composed.allocate(outW, outH);
    std::vector<const VideoFrameRGBA*> slotFrames;
    std::vector<float> chunk(static_cast<size_t>(sr) * 2);
    uint64_t audioFed = 0;
    auto feedAudioUpTo = [&](uint64_t target) {
        target = std::min<uint64_t>(target, static_cast<uint64_t>(actualFrames));
        while (audioFed < target) {
            const size_t want = static_cast<size_t>(std::min<uint64_t>(target - audioFed, chunk.size() / 2));
            const size_t got = wavIn.read(chunk.data(), want);
            if (got == 0) break;
            if (!writer.writeAudioInterleaved(chunk.data(), got)) return false;
            audioFed += got;
        }
        return true;
    };

    bool ok = true;
    for (uint64_t f = 0; f < totalVideoFrames && ok; ++f) {
        const double tSec = startSec + (static_cast<double>(f) / static_cast<double>(fps));
        slotFrames.clear();
        if (frameProvider) frameProvider(tSec, slotFrames);
        compositor.composeFrame(slotFrames, videoClips, composed);
        ok = writer.writeVideoRGBA(composed.pixels.data());
        if (ok) ok = feedAudioUpTo(static_cast<uint64_t>(std::llround(static_cast<double>(f + 1) * sr / fps)));
    }
    if (ok) ok = feedAudioUpTo(static_cast<uint64_t>(actualFrames));
    const std::string encName = writer.videoEncoderName();
    const std::string werr = writer.lastError();
    ok = writer.close() && ok;
    fs::remove(masterWavPath, ec);

    if (!ok) {
        res.errorMessage = "In-process MP4 muxing failed: " + werr;
        return res;
    }
    res.usedVideoEncoder = encName;
    res.renderedVideoFrames = static_cast<uint32_t>(totalVideoFrames);
    res.success = true;
    res.finalOutputPath = settings.outputPath;
    return res;
}

} // namespace atlas::video
