#pragma once

#include "atlas/graph/audio_graph.hpp"
#include "atlas/video/video_compositor.hpp"

#include <functional>
#include <string>
#include <vector>

namespace atlas::video {

enum class ExportFormat {
    WAV,
    MP4
};

struct UnifiedExportSettings {
    ExportFormat format{ExportFormat::WAV};
    std::string outputPath;
    SamplePos rangeStartSample{0};
    SamplePos rangeTotalSamples{48000};
    SamplePos maxTailSamples{96000}; // Up to 2s reverb/delay tail
    BufferSize audioBlockSize{256};

    // Video settings (used when format == MP4)
    AspectRatioMode aspect{AspectRatioMode::Landscape_16_9};
    LayoutTemplate layout{LayoutTemplate::Grid_4};
    uint32_t fps{30}; // 30 or 60 FPS
    std::string preferredEncoder; // Empty = auto-detect HW (NVENC/QSV/AMF) + CPU fallback
    std::string ffmpegExecutable{"ffmpeg"}; // legacy, ignored (export is in-process via libav*)
    uint32_t videoBitrate{16000000};        // 12-18 Mbps H.264 for 1080p
    bool realTimeBounce{false};             // 1x real-time render for RT-only VST3 plugins
};

struct UnifiedExportResult {
    bool success{false};
    std::string masterAudioWavPath;
    std::string finalOutputPath;
    SamplePos renderedAudioFrames{0};
    uint32_t renderedVideoFrames{0};
    std::string usedVideoEncoder;
    std::string errorMessage;
};

/// Callback supplying source RGBA frames for a given master timeline timestamp (seconds).
using VideoFrameProvider = std::function<void(double masterTimeSec,
                                              std::vector<const VideoFrameRGBA*>& outSlotFrames)>;

/// Section 8 — Unified Master Exporter.
/// ALWAYS renders the complete audio master FIRST through `AudioGraph::renderOfflineToWav`
/// (guaranteeing 100% inclusion of recorded audio, VSTi, MIDI, stems, JMC SIGNAL FX, VST3,
/// automations, buses, sends, PDC, and effect tails), and uses that exact master WAV as the
/// audio track of the MP4 composition. Never uses an alternate audio mixing path.
class UnifiedMasterExporter {
public:
    static UnifiedExportResult exportSession(graph::AudioGraph& audioGraph,
                                             const std::vector<VideoClipTrack>& videoClips,
                                             const VideoFrameProvider& frameProvider,
                                             const UnifiedExportSettings& settings);
};

} // namespace atlas::video
