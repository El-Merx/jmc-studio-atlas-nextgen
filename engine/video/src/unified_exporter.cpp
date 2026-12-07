#include "atlas/video/unified_exporter.hpp"
#include "atlas/video/video_capture_and_gpu.hpp"
#include "atlas/video/video_file_decoder.hpp"

#include <cstdio>
#ifndef _WIN32
#include <csignal>
#endif
#include <filesystem>

namespace fs = std::filesystem;

namespace atlas::video {

namespace {
FILE* openWritePipe(const std::string& cmd) {
#ifdef _WIN32
    return _popen(cmd.c_str(), "wb");
#else
    return popen(cmd.c_str(), "w");
#endif
}

int closePipe(FILE* p) {
    if (!p) return -1;
#ifdef _WIN32
    return _pclose(p);
#else
    return pclose(p);
#endif
}
} // namespace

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

    if (!audioGraph.renderOfflineToWav(masterWavPath,
                                       settings.rangeStartSample,
                                       settings.rangeTotalSamples,
                                       settings.audioBlockSize,
                                       settings.maxTailSamples)) {
        res.errorMessage = "AudioGraph::renderOfflineToWav failed for: " + masterWavPath;
        return res;
    }

    res.masterAudioWavPath = masterWavPath;
    res.renderedAudioFrames = settings.rangeTotalSamples;

    if (settings.format == ExportFormat::WAV) {
        res.success = true;
        res.finalOutputPath = masterWavPath;
        return res;
    }

    // -----------------------------------------------------------------------
    // STEP 2: Streaming Pipe Full-Resolution Video Composition + Master WAV Mux
    //         ZERO massive temporary .rgba files on disk; bounded single-frame RAM!
    // -----------------------------------------------------------------------
    VideoCompositor compositor;
    compositor.setCanvas(settings.aspect, settings.layout, PreviewQuality::Full);
    const uint32_t outW = compositor.outputWidth();
    const uint32_t outH = compositor.outputHeight();
    const uint32_t fps = (settings.fps == 60) ? 60u : 30u;

    const double sr = audioGraph.sampleRate() > 0.0 ? audioGraph.sampleRate() : 48000.0;
    const double startSec = static_cast<double>(settings.rangeStartSample) / sr;
    const double durationSec = static_cast<double>(settings.rangeTotalSamples) / sr;
    const uint32_t totalVideoFrames = std::max<uint32_t>(1u, static_cast<uint32_t>(durationSec * fps + 0.5));

    const auto hwCaps = detectHardwareCapabilities();
    const std::string encoder = !settings.preferredEncoder.empty()
                                    ? settings.preferredEncoder
                                    : hwCaps.preferredVideoEncoder;
    const std::string ffmpegExe = (settings.ffmpegExecutable.empty() || settings.ffmpegExecutable == "ffmpeg")
                                      ? resolveBundledToolPath("ffmpeg")
                                      : settings.ffmpegExecutable;

    // Candidate encoders (HW accelerated first -> LGPL/BSD CPU fallback)
    std::vector<std::string> encoderCandidates = {encoder};
    if (encoder != "libopenh264") encoderCandidates.push_back("libopenh264");
    encoderCandidates.push_back("mpeg4");

    VideoFrameRGBA composed;
    composed.allocate(outW, outH);
    std::vector<const VideoFrameRGBA*> slotFrames;

#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    bool muxOk = false;
    for (const auto& enc : encoderCandidates) {
        std::string cmd = "\"" + ffmpegExe + "\" -y -loglevel error"
                          " -f rawvideo -pixel_format rgba -video_size " +
                          std::to_string(outW) + "x" + std::to_string(outH) +
                          " -framerate " + std::to_string(fps) +
                          " -i pipe:0"
                          " -i \"" + masterWavPath + "\""
                          " -c:v " + enc + " -pix_fmt yuv420p"
                          " -c:a aac -b:a 320k -shortest \"" + settings.outputPath + "\"";
#ifdef _WIN32
        cmd = "\"" + cmd + "\"";
#endif
        FILE* pipe = openWritePipe(cmd);
        if (!pipe) continue;

        bool writeOk = true;
        for (uint32_t f = 0; f < totalVideoFrames; ++f) {
            const double tSec = startSec + (static_cast<double>(f) / static_cast<double>(fps));
            slotFrames.clear();
            if (frameProvider) {
                frameProvider(tSec, slotFrames);
            }
            compositor.composeFrame(slotFrames, videoClips, composed);
            const size_t written = std::fwrite(composed.pixels.data(), 1, composed.pixels.size(), pipe);
            if (written != composed.pixels.size()) {
                writeOk = false;
                break;
            }
        }
        const int rc = closePipe(pipe);
        if (writeOk && rc == 0) {
            res.usedVideoEncoder = enc;
            res.renderedVideoFrames = totalVideoFrames;
            muxOk = true;
            break;
        }
    }

    std::error_code ec;
    fs::remove(masterWavPath, ec);

    if (!muxOk) {
        res.errorMessage = "Streaming FFmpeg MP4 muxing failed (resolved binary: " + ffmpegExe + ").";
        return res;
    }

    res.success = true;
    res.finalOutputPath = settings.outputPath;
    return res;
}

} // namespace atlas::video
