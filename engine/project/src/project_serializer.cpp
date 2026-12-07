#include "atlas/project/project_serializer.hpp"
#include "atlas/core/wav_reader.hpp"
#include "atlas/dsp/jmc_signal_fx.hpp"
#include "atlas/midi/builtin_instruments.hpp"
#include "atlas/vst3/vst3_host.hpp"

#include <nlohmann/json.hpp>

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

static bool loadProjectLegacyTsv(const std::string& projectPath,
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
                if (c[2] == "Atlas Piano" || c[2] == "ATLAS Piano (Built-in)") inst = std::make_shared<midi::AtlasPianoInstrument>();
                else if (c[2] == "Atlas Drums" || c[2] == "ATLAS Drums (Built-in)") inst = std::make_shared<midi::AtlasDrumInstrument>();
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


namespace {
using json = nlohmann::json;

json automationToJson(const graph::AutomationLane& lane) {
    json a = json::array();
    for (const auto& p : lane.points()) a.push_back({{"pos", p.samplePos}, {"v", p.value}, {"curve", static_cast<uint32_t>(p.curve)}});
    return a;
}
void automationFromJson(const json& a, graph::AutomationLane& lane) {
    if (!a.is_array()) return;
    for (const auto& p : a) lane.addPoint(p.value("pos", int64_t{0}), p.value("v", 0.0f), static_cast<graph::AutomationCurve>(p.value("curve", 0u)));
}

json procToJson(const std::shared_ptr<dsp::IAudioProcessor>& p) {
    json j;
    j["name"] = std::string(p->name());
    j["bypassed"] = p->isBypassed();
    if (auto v = std::dynamic_pointer_cast<vst3::Vst3PluginInstance>(p)) {
        j["kind"] = "vst3";
        j["bundle"] = v->bundlePath();
        j["uid"] = v->classUidHex();
        j["state"] = bytesToHex(v->saveState());
    } else {
        j["kind"] = "native";
        json params = json::array();
        for (uint32_t i = 0; i < p->getParameterCount(); ++i) params.push_back(p->getParameterNormalized(i));
        j["params"] = params;
    }
    return j;
}

std::shared_ptr<dsp::IAudioProcessor> procFromJson(const json& j, ProjectMetadata& meta, const std::string& where) {
    const std::string kind = j.value("kind", "native");
    const std::string name = j.value("name", "");
    std::shared_ptr<dsp::IAudioProcessor> p;
    if (kind == "vst3") {
        auto v = std::make_shared<vst3::Vst3PluginInstance>();
        if (!v->load(j.value("bundle", ""), j.value("uid", ""))) {
            meta.warnings.push_back(where + ": VST3 no disponible: " + j.value("bundle", "") + " (" + v->lastError() + ")");
            return nullptr;
        }
        const std::string st = j.value("state", "");
        if (!st.empty()) v->loadState(hexToBytes(st));
        p = v;
    } else if (name == "ATLAS Piano (Built-in)" || name == "Atlas Piano") p = std::make_shared<midi::AtlasPianoInstrument>();
    else if (name == "ATLAS Drums (Built-in)" || name == "Atlas Drums") p = std::make_shared<midi::AtlasDrumInstrument>();
    else if (name == "JMC Noise Gate") p = std::make_shared<dsp::NoiseGateProcessor>();
    else if (name == "JMC De-Esser") p = std::make_shared<dsp::DeEsserProcessor>();
    else if (name == "JMC Parametric EQ") p = std::make_shared<dsp::ParametricEqProcessor>();
    else if (name == "JMC Compressor") p = std::make_shared<dsp::CompressorProcessor>();
    else if (name == "JMC Delay") p = std::make_shared<dsp::DelayProcessor>();
    else if (name == "JMC Reverb") p = std::make_shared<dsp::ReverbProcessor>();
    else if (name == "JMC Limiter") p = std::make_shared<dsp::LimiterProcessor>(64);
    if (!p) { meta.warnings.push_back(where + ": procesador desconocido '" + name + "'"); return nullptr; }
    if (kind != "vst3" && j.contains("params")) {
        uint32_t i = 0;
        for (const auto& v : j["params"]) p->setParameterNormalized(i++, v.get<double>());
    }
    p->setBypassed(j.value("bypassed", false));
    return p;
}

json videoClipToJson(const video::VideoClipTrack& c) {
    return {{"name", c.name}, {"source", c.sourcePath}, {"proxy", c.proxyPath}, {"slot", c.slotIndex},
            {"start", c.timelineStartSec}, {"duration", c.durationSec}, {"fps", c.sourceFps}, {"visible", c.visible},
            {"transform", {{"cl", c.transform.cropLeft}, {"cr", c.transform.cropRight}, {"ct", c.transform.cropTop},
                           {"cb", c.transform.cropBottom}, {"x", c.transform.posX}, {"y", c.transform.posY},
                           {"scale", c.transform.scale}, {"rot", c.transform.rotationDegrees}}},
            {"color", {{"exposure", c.color.exposure}, {"contrast", c.color.contrast}, {"saturation", c.color.saturation},
                       {"temperature", c.color.temperature}, {"brightness", c.color.brightness}}},
            {"calibration", {{"offsetMs", c.calibration.offsetMs}, {"driftPpm", c.calibration.driftPpm}}}};
}
video::VideoClipTrack videoClipFromJson(const json& j) {
    video::VideoClipTrack c;
    c.name = j.value("name", ""); c.sourcePath = j.value("source", ""); c.proxyPath = j.value("proxy", "");
    c.slotIndex = j.value("slot", 0u); c.timelineStartSec = j.value("start", 0.0); c.durationSec = j.value("duration", 0.0);
    c.sourceFps = j.value("fps", 30.0); c.visible = j.value("visible", true);
    const json t = j.value("transform", json::object());
    c.transform = {t.value("cl", 0.0f), t.value("cr", 0.0f), t.value("ct", 0.0f), t.value("cb", 0.0f),
                   t.value("x", 0.0f), t.value("y", 0.0f), t.value("scale", 1.0f), t.value("rot", 0)};
    const json k = j.value("color", json::object());
    c.color = {k.value("exposure", 0.0f), k.value("contrast", 1.0f), k.value("saturation", 1.0f),
               k.value("temperature", 0.0f), k.value("brightness", 0.0f)};
    const json cal = j.value("calibration", json::object());
    c.calibration = {cal.value("offsetMs", 0.0), cal.value("driftPpm", 0.0)};
    return c;
}

bool loadProjectJson(const std::string& path, ProjectMetadata& meta, graph::AudioGraph& g) {
    std::ifstream in(path);
    if (!in.is_open()) return false;
    json doc = json::parse(in, nullptr, false);
    if (doc.is_discarded() || !doc.is_object() || doc.value("format", "") != "atlasproj") return false;

    const json m = doc.value("meta", json::object());
    meta.projectName = m.value("name", meta.projectName);
    meta.version = doc.value("version", "2.0");
    meta.sampleRate = m.value("sampleRate", 48000.0);
    meta.bufferSize = m.value("bufferSize", 256u);
    meta.bpm = m.value("bpm", 120.0);
    meta.timeSigNum = m.value("timeSigNum", 4u);
    meta.timeSigDen = m.value("timeSigDen", 4u);
    meta.aspectMode = m.value("aspectMode", 0);
    meta.layoutTemplate = m.value("layoutTemplate", 0);
    meta.previewQuality = m.value("previewQuality", 0);
    g.setBpm(meta.bpm);
    g.setTimeSignature(meta.timeSigNum, meta.timeSigDen);
    if (doc.contains("tempoMap") && doc["tempoMap"].is_array() && !doc["tempoMap"].empty()) {
        core::TempoMap tm;
        tm.clear();
        for (const auto& ej : doc["tempoMap"]) {
            tm.addChange(core::TimeSignatureChange{
                ej.value("samplePos", SamplePos{0}),
                ej.value("bpm", meta.bpm),
                ej.value("num", 4u),
                ej.value("den", 4u)});
        }
        g.setTempoMap(tm);
    }

    for (const auto& tj : doc.value("tracks", json::array())) {
        const size_t id = g.addTrack(tj.value("name", "Track"));
        auto& t = g.track(id);
        const std::string where = "Pista " + std::to_string(id + 1);
        t.gainLinear = tj.value("gain", 1.0f); t.pan = tj.value("pan", 0.0f);
        t.mute = tj.value("mute", false); t.solo = tj.value("solo", false);
        t.recordArmed = tj.value("armed", false); t.inputMonitoring = tj.value("monitor", false);
        t.isBackingTrack = tj.value("backing", false);
        t.inputChannelOffset = static_cast<ChannelCount>(tj.value("inputOffset", 0u));
        t.recordChannels = static_cast<uint16_t>(tj.value("recordChannels", 1u));
        automationFromJson(tj.value("volAuto", json::array()), t.volumeAutomation);
        automationFromJson(tj.value("panAuto", json::array()), t.panAutomation);
        for (const auto& cj : tj.value("audioClips", json::array())) {
            graph::AudioClip clip;
            const std::string src = cj.value("source", "");
            const SamplePos off = cj.value("sourceOffset", int64_t{0});
            const SamplePos start = cj.value("start", int64_t{0});
            if (!core::loadRecordedTakeAsClip(src, start, static_cast<uint32_t>(off), clip)) {
                // Non-destructive: keep the clip entry (path + offsets) so it can be relinked later.
                clip = graph::AudioClip{};
                clip.timelineStart = start;
                clip.sourceFilePath = src;
                clip.sourceOffsetFrames = off;
                clip.channels = static_cast<ChannelCount>(cj.value("channels", 2u));
                meta.missingMedia.push_back(src);
            }
            t.clips.push_back(std::move(clip));
        }
        for (const auto& mj : tj.value("midiClips", json::array())) {
            midi::MidiClip mc;
            mc.name = mj.value("name", "MIDI");
            mc.timelineStartSample = mj.value("start", int64_t{0});
            mc.ppq = static_cast<uint16_t>(mj.value("ppq", 480u));
            for (const auto& n : mj.value("notes", json::array()))
                mc.addNote(n[0].get<int64_t>(), n[1].get<int64_t>(), static_cast<uint8_t>(n[2].get<int>()),
                           static_cast<uint8_t>(n[3].get<int>()), static_cast<uint8_t>(n[4].get<int>()));
            for (const auto& c : mj.value("cc", json::array()))
                mc.ccEvents.push_back({c[0].get<int64_t>(), static_cast<uint8_t>(c[1].get<int>()),
                                       static_cast<uint8_t>(c[2].get<int>()), static_cast<uint8_t>(c[3].get<int>())});
            t.midiClips.push_back(std::move(mc));
        }
        if (tj.contains("instrument") && !tj["instrument"].is_null())
            t.instrument = procFromJson(tj["instrument"], meta, where + " instrumento");
        for (const auto& ij : tj.value("inserts", json::array()))
            if (auto p = procFromJson(ij, meta, where + " insert")) t.inserts.push_back(std::move(p));
        for (const auto& sj : tj.value("sends", json::array()))
            t.sends.push_back({sj.value("bus", size_t{0}), sj.value("level", 0.5f), sj.value("pre", false)});
    }
    for (const auto& bj : doc.value("buses", json::array())) {
        const size_t id = g.addBus(bj.value("name", "Bus"));
        auto& b = g.bus(id);
        b.gainLinear = bj.value("gain", 1.0f); b.pan = bj.value("pan", 0.0f);
        b.mute = bj.value("mute", false); b.solo = bj.value("solo", false);
        b.routeToMaster = bj.value("routeToMaster", true);
        b.outputChannelOffset = static_cast<ChannelCount>(bj.value("outputOffset", 0u));
        for (const auto& ij : bj.value("inserts", json::array()))
            if (auto p = procFromJson(ij, meta, "Bus " + std::to_string(id + 1))) b.inserts.push_back(std::move(p));
    }
    const json ms = doc.value("master", json::object());
    g.setMasterGainLinear(ms.value("gain", 1.0f));
    g.setMasterOutputChannelOffset(static_cast<ChannelCount>(ms.value("outputOffset", 0u)));
    automationFromJson(ms.value("auto", json::array()), g.masterVolumeAutomation());
    for (const auto& ij : ms.value("inserts", json::array()))
        if (auto p = procFromJson(ij, meta, "Master")) g.addMasterInsert(std::move(p));

    meta.videoClips.clear();
    for (const auto& vj : doc.value("video", json::array())) {
        auto vc = videoClipFromJson(vj);
        if (!vc.sourcePath.empty() && !fs::exists(vc.sourcePath)) meta.missingMedia.push_back(vc.sourcePath);
        meta.videoClips.push_back(std::move(vc));
    }
    return true;
}
} // namespace

bool saveProjectAtomic(const std::string& projectPath, const ProjectMetadata& meta, const graph::AudioGraph& g) {
    using json = nlohmann::json;
    json doc;
    doc["format"] = "atlasproj";
    doc["version"] = "2.0";
    doc["meta"] = {{"name", meta.projectName}, {"sampleRate", meta.sampleRate}, {"bufferSize", meta.bufferSize},
                   {"bpm", meta.bpm}, {"timeSigNum", meta.timeSigNum}, {"timeSigDen", meta.timeSigDen},
                   {"aspectMode", meta.aspectMode}, {"layoutTemplate", meta.layoutTemplate},
                   {"previewQuality", meta.previewQuality}};
    json tmap = json::array();
    const auto tm = g.tempoMap();
    for (size_t i = 0; i < tm.size(); ++i) {
        const auto& e = tm[i];
        tmap.push_back({{"samplePos", e.samplePosition}, {"bpm", e.bpm}, {"num", e.numerator}, {"den", e.denominator}});
    }
    doc["tempoMap"] = tmap;
    json tracks = json::array();
    for (size_t i = 0; i < g.trackCount(); ++i) {
        const auto& t = g.track(i);
        json tj = {{"name", t.name}, {"gain", t.gainLinear.load()}, {"pan", t.pan.load()}, {"mute", t.mute.load()},
                   {"solo", t.solo.load()}, {"armed", t.recordArmed.load()}, {"monitor", t.inputMonitoring.load()},
                   {"backing", t.isBackingTrack}, {"inputOffset", t.inputChannelOffset},
                   {"recordChannels", t.recordChannels}, {"volAuto", automationToJson(t.volumeAutomation)},
                   {"panAuto", automationToJson(t.panAutomation)}};
        json acs = json::array();
        for (const auto& c : t.clips)
            acs.push_back({{"source", c.sourceFilePath}, {"start", c.timelineStart}, {"sourceOffset", c.sourceOffsetFrames},
                           {"channels", c.channels}, {"length", c.lengthFrames()}});
        tj["audioClips"] = acs;
        json mcs = json::array();
        for (const auto& mc : t.midiClips) {
            json notes = json::array(), cc = json::array();
            for (const auto& n : mc.notes) notes.push_back({n.startTick, n.durationTicks, n.pitch, n.velocity, n.channel});
            for (const auto& c : mc.ccEvents) cc.push_back({c.tick, c.channel, c.controller, c.value});
            mcs.push_back({{"name", mc.name}, {"start", mc.timelineStartSample}, {"ppq", mc.ppq}, {"notes", notes}, {"cc", cc}});
        }
        tj["midiClips"] = mcs;
        tj["instrument"] = t.instrument ? procToJson(t.instrument) : json(nullptr);
        json ins = json::array();
        for (const auto& p : t.inserts) if (p) ins.push_back(procToJson(p));
        tj["inserts"] = ins;
        json snd = json::array();
        for (const auto& s : t.sends) snd.push_back({{"bus", s.targetBusIndex}, {"level", s.sendGainLinear}, {"pre", s.preFader}});
        tj["sends"] = snd;
        tracks.push_back(std::move(tj));
    }
    doc["tracks"] = tracks;
    json buses = json::array();
    auto& gm = const_cast<graph::AudioGraph&>(g);
    for (size_t i = 0; i < g.busCount(); ++i) {
        const auto& b = gm.bus(i);
        json ins = json::array();
        for (const auto& p : b.inserts) if (p) ins.push_back(procToJson(p));
        buses.push_back({{"name", b.name}, {"gain", b.gainLinear.load()}, {"pan", b.pan.load()},
                         {"mute", b.mute.load()}, {"solo", b.solo.load()},
                         {"routeToMaster", b.routeToMaster.load()}, {"outputOffset", b.outputChannelOffset.load()},
                         {"inserts", ins}});
    }
    doc["buses"] = buses;
    json minserts = json::array();
    for (const auto& p : g.masterInserts()) if (p) minserts.push_back(procToJson(p));
    doc["master"] = {{"gain", g.masterGainLinear()}, {"outputOffset", g.masterOutputChannelOffset()},
                     {"auto", automationToJson(g.masterVolumeAutomation())}, {"inserts", minserts}};
    json vids = json::array();
    for (const auto& v : meta.videoClips) vids.push_back(videoClipToJson(v));
    doc["video"] = vids;

    const std::string tmpPath = projectPath + ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::trunc | std::ios::binary);
        if (!out.is_open()) return false;
        out << doc.dump(1);
        out.flush();
        if (!out.good()) return false;
    }
    std::error_code ec;
    fs::rename(tmpPath, projectPath, ec);
    if (ec) {
        fs::remove(projectPath, ec);
        ec.clear();
        fs::rename(tmpPath, projectPath, ec);
    }
    return !ec;
}

bool loadProject(const std::string& projectPath, ProjectMetadata& outMeta, graph::AudioGraph& outGraph) {
    {
        std::ifstream in(projectPath);
        if (!in.is_open()) return false;
        int c = in.peek();
        while (c == ' ' || c == '\n' || c == '\r' || c == '\t') { in.get(); c = in.peek(); }
        if (c == '{') {
            in.close();
            return loadProjectJson(projectPath, outMeta, outGraph);
        }
    }
    return loadProjectLegacyTsv(projectPath, outMeta, outGraph);
}

} // namespace atlas::project
