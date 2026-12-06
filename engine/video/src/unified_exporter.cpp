#include "atlas/video/unified_exporter.hpp"
#include "atlas/video/video_capture_and_gpu.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>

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
    // STEP 2: Full-Resolution Video Composition + Mux with Exact Master WAV
    //         (Preview proxy quality NEVER affects final export!)
    // -----------------------------------------------------------------------
    VideoCompositor compositor;
    compositor.setCanvas(settings.aspect, settings.layout, PreviewQuality::Full);
    const uint32_t outW = compositor.outputWidth();
    const uint32_t outH = compositor.outputHeight();
    const uint32_t fps = (settings.fps == 60) ? 60u : 30u;

    const double sr = audioGraph.sampleRate() > 0.0 ? audioGraph.sampleRate() : 48000.0;
    const double durationSec = static_cast<double>(settings.rangeTotalSamples) / sr;
    const uint32_t totalVideoFrames = std::max<uint32_t>(1u, static_cast<uint32_t>(durationSec * fps + 0.5));

    const auto hwCaps = detectHardwareCapabilities();
    const std::string encoder = !settings.preferredEncoder.empty()
                                    ? settings.preferredEncoder
                                    : hwCaps.preferredVideoEncoder;
    res.usedVideoEncoder = encoder;

    // Compose raw RGBA stream into temporary file for clean FFmpeg muxing with master WAV
    const std::string rawVideoPath = settings.outputPath + ".atlas_video_tmp.rgba";
    {
        std::ofstream rawOut(rawVideoPath, std::ios::binary | std::ios::trunc);
        if (!rawOut.is_open()) {
            res.errorMessage = "Could not open temporary raw video buffer.";
            return res;
        }
        VideoFrameRGBA composed;
        composed.allocate(outW, outH);
        std::vector<const VideoFrameRGBA*> slotFrames;

        for (uint32_t f = 0; f < totalVideoFrames; ++f) {
            const double tSec = static_cast<double>(f) / static_cast<double>(fps);
            slotFrames.clear();
            if (frameProvider) {
                frameProvider(tSec, slotFrames);
            }
            compositor.composeFrame(slotFrames, videoClips, composed);
            rawOut.write(reinterpret_cast<const char*>(composed.pixels.data()),
                         static_cast<std::streamsize>(composed.pixels.size()));
        }
        res.renderedVideoFrames = totalVideoFrames;
    }

    // Try preferred encoder first, then fallback to CPU mpeg4/openh264 if HW encoder unavailable
    std::vector<std::string> encoderCandidates = {encoder};
    if (encoder != "libopenh264") encoderCandidates.push_back("libopenh264");
    encoderCandidates.push_back("mpeg4");

    bool muxOk = false;
    for (const auto& enc : encoderCandidates) {
        std::string cmd = "\"" + settings.ffmpegExecutable + "\" -y -loglevel error"
                          " -f rawvideo -pixel_format rgba -video_size " +
                          std::to_string(outW) + "x" + std::to_string(outH) +
                          " -framerate " + std::to_string(fps) +
                          " -i \"" + rawVideoPath + "\""
                          " -i \"" + masterWavPath + "\""
                          " -c:v " + enc + " -pix_fmt yuv420p"
                          " -c:a aac -b:a 320k -shortest \"" + settings.outputPath + "\"";
#ifdef _WIN32
        cmd = "\"" + cmd + "\"";
#endif
        if (std::system(cmd.c_str()) == 0) {
            res.usedVideoEncoder = enc;
            muxOk = true;
            break;
        }
    }

    std::error_code ec;
    fs::remove(rawVideoPath, ec);
    fs::remove(masterWavPath, ec);

    if (!muxOk) {
        res.errorMessage = "FFmpeg MP4 muxing failed (ensure LGPL ffmpeg binary is available on PATH).";
        return res;
    }

    res.success = true;
    res.finalOutputPath = settings.outputPath;
    return res;
}

} // namespace atlas::video
