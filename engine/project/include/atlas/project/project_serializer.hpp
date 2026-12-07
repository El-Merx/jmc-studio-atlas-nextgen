#pragma once

#include "atlas/core/types.hpp"
#include "atlas/graph/audio_graph.hpp"
#include "atlas/video/video_types.hpp"

#include <string>
#include <vector>

namespace atlas::project {

struct ProjectMetadata {
    std::string projectName{"Untitled ATLAS Session"};
    std::string version{"2.0"};
    SampleRate sampleRate{48000.0};
    BufferSize bufferSize{256};
    double bpm{120.0};
    uint32_t timeSigNum{4};
    uint32_t timeSigDen{4};
    // Canvas / video state (CRIT-03)
    int aspectMode{0};
    int layoutTemplate{0};
    int previewQuality{0};
    std::vector<video::VideoClipTrack> videoClips;
    // Filled by loadProject(): media that could not be found (non-destructive, relink-able) and
    // plugins/processors that could not be restored.
    std::vector<std::string> missingMedia;
    std::vector<std::string> warnings;
};

/// Crash-safe atomic project serializer (writes to .tmp then atomically renames to target).
/// Preserves track mixer settings, backing-track flags, MIDI clips, automation lanes,
/// buses, sends, and FX bypass/parameter states.
bool saveProjectAtomic(const std::string& projectPath,
                       const ProjectMetadata& meta,
                       const graph::AudioGraph& graph);

bool loadProject(const std::string& projectPath,
                 ProjectMetadata& outMeta,
                 graph::AudioGraph& outGraph);

} // namespace atlas::project
