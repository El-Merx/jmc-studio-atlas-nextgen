#include "atlas/project/project_serializer.hpp"
#include "atlas/core/wav_reader.hpp"
#include "atlas/dsp/jmc_signal_fx.hpp"
#include "atlas/midi/builtin_instruments.hpp"
#include "atlas/vst3/vst3_host.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace atlas::project {

namespace {
std::vector<std::string> splitTab(const std::string& line) {
    std::vector<std::string> cols;
    std::stringstream ss(line);
    std::string item;
    while (std::getline(ss, item, '\t')) {
        cols.push_back(item);
    }
    return cols;
}

std::string bytesToHex(const std::vector<uint8_t>& data) {
    std::string out;
    out.reserve(data.size() * 2);
    char buf[3]{};
    for (uint8_t b : data) {
        std::snprintf(buf, sizeof(buf), "%02X", static_cast<unsigned int>(b));
        out.append(buf, 2);
    }
    return out;
}

std::vector<uint8_t> hexToBytes(const std::string& hex) {
    std::vector<uint8_t> out;
    if (hex.size() < 2) return out;
    out.reserve(hex.size() / 2);
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        const int hi = nib(hex[i]);
        const int lo = nib(hex[i + 1]);
        if (hi < 0 || lo < 0) break;
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return out;
}
} // namespace

bool saveProjectAtomic(const std::string& projectPath,
                       const ProjectMetadata& meta,
                       const graph::AudioGraph& graph) {
    const std::string tmpPath = projectPath + ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::trunc);
        if (!out.is_open()) return false;

        out << "ATLAS_PROJECT\t" << meta.version << "\n";
        out << "META\t" << meta.projectName << "\t" << meta.sampleRate << "\t"
            << meta.bufferSize << "\t" << meta.bpm << "\t"
            << meta.timeSigNum << "\t" << meta.timeSigDen << "\n";

        for (size_t i = 0; i < graph.trackCount(); ++i) {
            const auto& t = graph.track(i);
            out << "TRACK\t" << t.name << "\t" << t.gainLinear << "\t" << t.pan << "\t"
                << (t.mute ? 1 : 0) << "\t" << (t.solo ? 1 : 0) << "\t"
                << (t.inputMonitoring ? 1 : 0) << "\t" << (t.isBackingTrack ? 1 : 0) << "\t"
                << t.inputChannelOffset << "\t" << t.recordChannels << "\n";

            for (const auto& pt : t.volumeAutomation.points()) {
                out << "AUTO_VOL\t" << i << "\t" << pt.samplePos << "\t" << pt.value << "\t"
                    << static_cast<uint32_t>(pt.curve) << "\n";
            }
            for (const auto& pt : t.panAutomation.points()) {
                out << "AUTO_PAN\t" << i << "\t" << pt.samplePos << "\t" << pt.value << "\t"
                    << static_cast<uint32_t>(pt.curve) << "\n";
            }
            for (const auto& ac : t.clips) {
                if (!ac.sourceFilePath.empty()) {
                    out << "AUDIOCLIP\t" << i << "\t" << ac.timelineStart << "\t"
                        << ac.channels << "\t" << ac.sourceFilePath << "\n";
                }
            }
            for (const auto& mc : t.midiClips) {
                out << "MIDICLIP\t" << i << "\t" << mc.name << "\t" << mc.timelineStartSample << "\t" << mc.ppq << "\n";
                for (const auto& n : mc.notes) {
                    out << "NOTE\t" << i << "\t" << n.startTick << "\t" << n.durationTicks << "\t"
                        << static_cast<int>(n.pitch) << "\t" << static_cast<int>(n.velocity) << "\t"
                        << static_cast<int>(n.channel) << "\n";
                }
            }
            if (t.instrument) {
                if (auto vst = std::dynamic_pointer_cast<vst3::Vst3PluginInstance>(t.instrument)) {
                    const std::string hexState = bytesToHex(vst->saveState());
                    out << "VST3_INST\t" << i << "\t" << vst->bundlePath() << "\t"
                        << vst->classUidHex() << "\t" << (vst->isBypassed() ? 1 : 0) << "\t"
                        << hexState << "\n";
                } else {
                    out << "INST\t" << i << "\t" << t.instrument->name() << "\t"
                        << (t.instrument->isBypassed() ? 1 : 0) << "\n";
                }
            }
            for (size_t fxIdx = 0; fxIdx < t.inserts.size(); ++fxIdx) {
                const auto& fx = t.inserts[fxIdx];
                if (!fx) continue;
                if (auto vst = std::dynamic_pointer_cast<vst3::Vst3PluginInstance>(fx)) {
                    const std::string hexState = bytesToHex(vst->saveState());
                    out << "VST3_FX\t" << i << "\t" << vst->bundlePath() << "\t"
                        << vst->classUidHex() << "\t" << (vst->isBypassed() ? 1 : 0) << "\t"
                        << hexState << "\n";
                } else {
                    out << "FX\t" << i << "\t" << fx->name() << "\t" << (fx->isBypassed() ? 1 : 0);
                    const uint32_t pCount = fx->getParameterCount();
                    out << "\t" << pCount;
                    for (uint32_t p = 0; p < pCount; ++p) {
                        out << "\t" << fx->getParameterNormalized(p);
                    }
                    out << "\n";
                }
            }
        }

        out.flush();
        if (!out.good()) return false;
    }

    std::error_code ec;
    fs::rename(tmpPath, projectPath, ec);
    if (ec) {
        // Fallback on Windows if destination exists
        fs::remove(projectPath, ec);
        ec.clear();
        fs::rename(tmpPath, projectPath, ec);
    }
    return !ec;
}

bool loadProject(const std::string& projectPath,
                 ProjectMetadata& outMeta,
                 graph::AudioGraph& outGraph) {
    std::ifstream in(projectPath);
    if (!in.is_open()) return false;

    std::string line;
    if (!std::getline(in, line) || line.rfind("ATLAS_PROJECT", 0) != 0) {
        return false;
    }

    while (std::getline(in, line)) {
        if (line.empty()) continue;
        if (line.back() == '\r') line.pop_back();
        const auto c = splitTab(line);
        if (c.empty()) continue;

        if (c[0] == "META" && c.size() >= 7) {
            outMeta.projectName = c[1];
            outMeta.sampleRate = std::stod(c[2]);
            outMeta.bufferSize = static_cast<BufferSize>(std::stoul(c[3]));
            outMeta.bpm = std::stod(c[4]);
            outMeta.timeSigNum = static_cast<uint32_t>(std::stoul(c[5]));
            outMeta.timeSigDen = static_cast<uint32_t>(std::stoul(c[6]));
            outGraph.setBpm(outMeta.bpm);
        } else if (c[0] == "TRACK" && c.size() >= 8) {
            const size_t tid = outGraph.addTrack(c[1]);
            auto& t = outGraph.track(tid);
            t.gainLinear = std::stof(c[2]);
            t.pan = std::stof(c[3]);
            t.mute = (c[4] == "1");
            t.solo = (c[5] == "1");
            t.inputMonitoring = (c[6] == "1");
            t.isBackingTrack = (c[7] == "1");
            if (c.size() >= 10) {
                t.inputChannelOffset = static_cast<ChannelCount>(std::stoul(c[8]));
                t.recordChannels = static_cast<uint16_t>(std::stoul(c[9]));
            }
        } else if (c[0] == "AUTO_VOL" && c.size() >= 5) {
            const size_t tid = static_cast<size_t>(std::stoull(c[1]));
            if (tid < outGraph.trackCount()) {
                outGraph.track(tid).volumeAutomation.addPoint(
                    std::stoll(c[2]), std::stof(c[3]),
                    static_cast<graph::AutomationCurve>(std::stoul(c[4])));
            }
        } else if (c[0] == "AUTO_PAN" && c.size() >= 5) {
            const size_t tid = static_cast<size_t>(std::stoull(c[1]));
            if (tid < outGraph.trackCount()) {
                outGraph.track(tid).panAutomation.addPoint(
                    std::stoll(c[2]), std::stof(c[3]),
                    static_cast<graph::AutomationCurve>(std::stoul(c[4])));
            }
        } else if (c[0] == "AUDIOCLIP" && c.size() >= 5) {
            const size_t tid = static_cast<size_t>(std::stoull(c[1]));
            if (tid < outGraph.trackCount()) {
                graph::AudioClip clip;
                if (core::loadRecordedTakeAsClip(c[4], std::stoll(c[2]), 0, clip)) {
                    clip.sourceFilePath = c[4];
                    outGraph.track(tid).clips.push_back(std::move(clip));
                }
            }
        } else if (c[0] == "MIDICLIP" && c.size() >= 5) {
            const size_t tid = static_cast<size_t>(std::stoull(c[1]));
            if (tid < outGraph.trackCount()) {
                midi::MidiClip mc;
                mc.name = c[2];
                mc.timelineStartSample = std::stoll(c[3]);
                mc.ppq = static_cast<uint16_t>(std::stoul(c[4]));
                outGraph.track(tid).midiClips.push_back(std::move(mc));
            }
        } else if (c[0] == "NOTE" && c.size() >= 7) {
            const size_t tid = static_cast<size_t>(std::stoull(c[1]));
            if (tid < outGraph.trackCount() && !outGraph.track(tid).midiClips.empty()) {
                outGraph.track(tid).midiClips.back().addNote(
                    std::stoll(c[2]), std::stoll(c[3]),
                    static_cast<uint8_t>(std::stoi(c[4])),
                    static_cast<uint8_t>(std::stoi(c[5])),
                    static_cast<uint8_t>(std::stoi(c[6])));
            }
        } else if (c[0] == "INST" && c.size() >= 4) {
            const size_t tid = static_cast<size_t>(std::stoull(c[1]));
            if (tid < outGraph.trackCount()) {
                std::shared_ptr<dsp::IAudioProcessor> inst;
                if (c[2] == "Atlas Piano") inst = std::make_shared<midi::AtlasPianoInstrument>();
                else if (c[2] == "Atlas Drums") inst = std::make_shared<midi::AtlasDrumInstrument>();
                if (inst) {
                    inst->setBypassed(c[3] == "1");
                    outGraph.track(tid).instrument = std::move(inst);
                }
            }
        } else if (c[0] == "VST3_INST" && c.size() >= 5) {
            const size_t tid = static_cast<size_t>(std::stoull(c[1]));
            if (tid < outGraph.trackCount()) {
                auto vst = std::make_shared<vst3::Vst3PluginInstance>();
                if (vst->load(c[2], c[3])) {
                    vst->setBypassed(c[4] == "1");
                    if (c.size() >= 6 && !c[5].empty()) {
                        vst->loadState(hexToBytes(c[5]));
                    }
                    outGraph.track(tid).instrument = std::move(vst);
                }
            }
        } else if (c[0] == "VST3_FX" && c.size() >= 5) {
            const size_t tid = static_cast<size_t>(std::stoull(c[1]));
            if (tid < outGraph.trackCount()) {
                auto vst = std::make_shared<vst3::Vst3PluginInstance>();
                if (vst->load(c[2], c[3])) {
                    vst->setBypassed(c[4] == "1");
                    if (c.size() >= 6 && !c[5].empty()) {
                        vst->loadState(hexToBytes(c[5]));
                    }
                    outGraph.track(tid).inserts.push_back(std::move(vst));
                }
            }
        } else if (c[0] == "FX" && c.size() >= 5) {
            const size_t tid = static_cast<size_t>(std::stoull(c[1]));
            if (tid < outGraph.trackCount()) {
                std::shared_ptr<dsp::IAudioProcessor> fx;
                if (c[2] == "JMC Noise Gate") fx = std::make_shared<dsp::NoiseGateProcessor>();
                else if (c[2] == "JMC De-Esser") fx = std::make_shared<dsp::DeEsserProcessor>();
                else if (c[2] == "JMC Parametric EQ") fx = std::make_shared<dsp::ParametricEqProcessor>();
                else if (c[2] == "JMC Compressor") fx = std::make_shared<dsp::CompressorProcessor>();
                else if (c[2] == "JMC Delay") fx = std::make_shared<dsp::DelayProcessor>();
                else if (c[2] == "JMC Reverb") fx = std::make_shared<dsp::ReverbProcessor>();
                else if (c[2] == "JMC Limiter") fx = std::make_shared<dsp::LimiterProcessor>(64);
                if (fx) {
                    fx->setBypassed(c[3] == "1");
                    const uint32_t pCount = static_cast<uint32_t>(std::stoul(c[4]));
                    for (uint32_t p = 0; p < pCount && (5 + p) < c.size(); ++p) {
                        fx->setParameterNormalized(p, std::stod(c[5 + p]));
                    }
                    outGraph.track(tid).inserts.push_back(std::move(fx));
                }
            }
        }
    }

    return true;
}

} // namespace atlas::project
