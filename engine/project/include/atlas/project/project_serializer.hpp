#pragma once

#include "atlas/core/types.hpp"
#include "atlas/graph/audio_graph.hpp"

#include <string>
#include <vector>

namespace atlas::project {

struct ProjectMetadata {
    std::string projectName{"Untitled ATLAS Session"};
    std::string version{"1.0"};
    SampleRate sampleRate{48000.0};
    BufferSize bufferSize{256};
    double bpm{120.0};
    uint32_t timeSigNum{4};
    uint32_t timeSigDen{4};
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
