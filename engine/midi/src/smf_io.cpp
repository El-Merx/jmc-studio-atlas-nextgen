#include "atlas/midi/smf_io.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>

namespace atlas::midi {

namespace {

uint16_t readBE16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t readBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

void writeBE16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void writeBE32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void writeVLQ(std::vector<uint8_t>& out, uint32_t value) {
    uint8_t buf[5]{};
    int count = 0;
    buf[count++] = static_cast<uint8_t>(value & 0x7Fu);
    value >>= 7;
    while (value > 0) {
        buf[count++] = static_cast<uint8_t>((value & 0x7Fu) | 0x80u);
        value >>= 7;
    }
    for (int i = count - 1; i >= 0; --i) {
        out.push_back(buf[i]);
    }
}

bool readVLQ(const uint8_t* data, size_t len, size_t& pos, uint32_t& outValue) {
    outValue = 0;
    for (int i = 0; i < 4; ++i) {
        if (pos >= len) return false;
        const uint8_t b = data[pos++];
        outValue = (outValue << 7) | (b & 0x7Fu);
        if ((b & 0x80u) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace

bool readStandardMidiFile(const std::string& path, SmfDocument& outDoc) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() < 14 || std::memcmp(bytes.data(), "MThd", 4) != 0) {
        return false;
    }

    const uint32_t headerLen = readBE32(bytes.data() + 4);
    if (headerLen < 6 || 8 + headerLen > bytes.size()) {
        return false;
    }

    outDoc = SmfDocument{};
    outDoc.format = readBE16(bytes.data() + 8);
    const uint16_t numTracks = readBE16(bytes.data() + 10);
    const uint16_t division = readBE16(bytes.data() + 12);
    if ((division & 0x8000u) != 0 || division == 0) {
        return false; // SMPTE division unsupported; standard PPQ required
    }
    outDoc.ppq = division;

    size_t pos = 8 + headerLen;
    for (uint16_t trk = 0; trk < numTracks && pos + 8 <= bytes.size(); ++trk) {
        if (std::memcmp(bytes.data() + pos, "MTrk", 4) != 0) {
            break;
        }
        const uint32_t trkLen = readBE32(bytes.data() + pos + 4);
        pos += 8;
        if (pos + trkLen > bytes.size()) {
            break;
        }

        const uint8_t* trkData = bytes.data() + pos;
        size_t p = 0;
        int64_t absTick = 0;
        uint8_t runningStatus = 0;

        MidiClip clip;
        clip.name = "Track " + std::to_string(trk + 1);
        clip.ppq = outDoc.ppq;

        // Active notes keyed by (channel << 8 | pitch) -> (startTick, velocity)
        std::map<uint16_t, std::pair<int64_t, uint8_t>> activeNotes;

        while (p < trkLen) {
            uint32_t delta = 0;
            if (!readVLQ(trkData, trkLen, p, delta)) break;
            absTick += static_cast<int64_t>(delta);
            if (p >= trkLen) break;

            uint8_t status = trkData[p];
            if (status < 0x80u) {
                status = runningStatus;
            } else {
                ++p;
                if (status < 0xF0u) {
                    runningStatus = status;
                }
            }

            if (status == 0xFFu) {
                // Meta event
                if (p >= trkLen) break;
                const uint8_t metaType = trkData[p++];
                uint32_t metaLen = 0;
                if (!readVLQ(trkData, trkLen, p, metaLen) || p + metaLen > trkLen) break;

                if (metaType == 0x03u && metaLen > 0) {
                    clip.name.assign(reinterpret_cast<const char*>(trkData + p), metaLen);
                } else if (metaType == 0x51u && metaLen == 3) {
                    const uint32_t usPerQuarter =
                        (static_cast<uint32_t>(trkData[p]) << 16) |
                        (static_cast<uint32_t>(trkData[p + 1]) << 8) |
                        static_cast<uint32_t>(trkData[p + 2]);
                    if (usPerQuarter > 0) {
                        outDoc.tempoEvents.push_back(SmfTempoEvent{absTick, 60000000.0 / static_cast<double>(usPerQuarter)});
                    }
                } else if (metaType == 0x58u && metaLen >= 2) {
                    const uint8_t num = trkData[p];
                    const uint8_t den = static_cast<uint8_t>(1u << trkData[p + 1]);
                    outDoc.timeSignatureEvents.push_back(SmfTimeSignatureEvent{absTick, num, den});
                }
                p += metaLen;
            } else if (status == 0xF0u || status == 0xF7u) {
                // SysEx
                uint32_t syxLen = 0;
                if (!readVLQ(trkData, trkLen, p, syxLen) || p + syxLen > trkLen) break;
                p += syxLen;
            } else {
                const uint8_t type = status & 0xF0u;
                const uint8_t ch = status & 0x0Fu;
                const size_t dataBytes = (type == 0xC0u || type == 0xD0u) ? 1 : 2;
                if (p + dataBytes > trkLen) break;
                const uint8_t d1 = trkData[p++];
                const uint8_t d2 = (dataBytes == 2) ? trkData[p++] : 0;

                if (type == 0x90u && d2 > 0) {
                    const uint16_t key = static_cast<uint16_t>((ch << 8) | d1);
                    activeNotes[key] = {absTick, d2};
                } else if (type == 0x80u || (type == 0x90u && d2 == 0)) {
                    const uint16_t key = static_cast<uint16_t>((ch << 8) | d1);
                    const auto it = activeNotes.find(key);
                    if (it != activeNotes.end()) {
                        const int64_t dur = std::max<int64_t>(1, absTick - it->second.first);
                        clip.addNote(it->second.first, dur, d1, it->second.second, ch);
                        activeNotes.erase(it);
                    }
                } else if (type == 0xB0u) {
                    clip.ccEvents.push_back(MidiCCPoint{absTick, ch, d1, d2});
                }
            }
        }

        if (!clip.notes.empty() || !clip.ccEvents.empty() || numTracks == 1) {
            outDoc.tracks.push_back(std::move(clip));
        }

        pos += trkLen;
    }

    return true;
}

bool writeStandardMidiFile(const std::string& path, const SmfDocument& doc) {
    struct RawEvent {
        int64_t tick{0};
        uint32_t order{0};
        std::vector<uint8_t> bytes;
    };

    std::vector<std::vector<uint8_t>> encodedTracks;

    auto encodeTrackEvents = [](std::vector<RawEvent>& events) {
        std::sort(events.begin(), events.end(), [](const RawEvent& a, const RawEvent& b) {
            if (a.tick != b.tick) return a.tick < b.tick;
            return a.order < b.order;
        });
        std::vector<uint8_t> trk;
        int64_t lastTick = 0;
        for (const auto& ev : events) {
            const uint32_t delta = static_cast<uint32_t>(std::max<int64_t>(0, ev.tick - lastTick));
            writeVLQ(trk, delta);
            trk.insert(trk.end(), ev.bytes.begin(), ev.bytes.end());
            lastTick = ev.tick;
        }
        // End of Track meta-event
        writeVLQ(trk, 0);
        trk.push_back(0xFFu);
        trk.push_back(0x2Fu);
        trk.push_back(0x00u);
        return trk;
    };

    // Track 0: Conductor track (tempo + time signatures)
    {
        std::vector<RawEvent> metaEvents;
        uint32_t ord = 0;
        for (const auto& t : doc.tempoEvents) {
            const uint32_t usPerQ = static_cast<uint32_t>(std::llround(60000000.0 / std::max(20.0, t.bpm)));
            RawEvent ev;
            ev.tick = t.tick;
            ev.order = ord++;
            ev.bytes = {0xFFu, 0x51u, 0x03u,
                        static_cast<uint8_t>((usPerQ >> 16) & 0xFFu),
                        static_cast<uint8_t>((usPerQ >> 8) & 0xFFu),
                        static_cast<uint8_t>(usPerQ & 0xFFu)};
            metaEvents.push_back(std::move(ev));
        }
        for (const auto& ts : doc.timeSignatureEvents) {
            uint8_t denPow = 2;
            uint8_t d = ts.denominator;
            uint8_t p = 0;
            while (d > 1) { d >>= 1; ++p; }
            denPow = p;
            RawEvent ev;
            ev.tick = ts.tick;
            ev.order = ord++;
            ev.bytes = {0xFFu, 0x58u, 0x04u, ts.numerator, denPow, 24u, 8u};
            metaEvents.push_back(std::move(ev));
        }
        encodedTracks.push_back(encodeTrackEvents(metaEvents));
    }

    // Musical tracks
    for (const auto& clip : doc.tracks) {
        std::vector<RawEvent> events;
        uint32_t ord = 0;

        if (!clip.name.empty()) {
            RawEvent nameEv;
            nameEv.tick = 0;
            nameEv.order = ord++;
            nameEv.bytes.push_back(0xFFu);
            nameEv.bytes.push_back(0x03u);
            writeVLQ(nameEv.bytes, static_cast<uint32_t>(clip.name.size()));
            nameEv.bytes.insert(nameEv.bytes.end(), clip.name.begin(), clip.name.end());
            events.push_back(std::move(nameEv));
        }

        for (const auto& n : clip.notes) {
            RawEvent onEv;
            onEv.tick = n.startTick;
            onEv.order = ord++;
            onEv.bytes = {static_cast<uint8_t>(0x90u | (n.channel & 0x0Fu)), n.pitch, n.velocity};
            events.push_back(std::move(onEv));

            RawEvent offEv;
            offEv.tick = n.startTick + n.durationTicks;
            offEv.order = ord++;
            offEv.bytes = {static_cast<uint8_t>(0x80u | (n.channel & 0x0Fu)), n.pitch, 0u};
            events.push_back(std::move(offEv));
        }

        for (const auto& cc : clip.ccEvents) {
            RawEvent ccEv;
            ccEv.tick = cc.tick;
            ccEv.order = ord++;
            ccEv.bytes = {static_cast<uint8_t>(0xB0u | (cc.channel & 0x0Fu)), cc.controller, cc.value};
            events.push_back(std::move(ccEv));
        }

        encodedTracks.push_back(encodeTrackEvents(events));
    }

    std::vector<uint8_t> fileBytes;
    fileBytes.insert(fileBytes.end(), {'M', 'T', 'h', 'd'});
    writeBE32(fileBytes, 6u);
    writeBE16(fileBytes, 1u); // SMF Type 1
    writeBE16(fileBytes, static_cast<uint16_t>(encodedTracks.size()));
    writeBE16(fileBytes, doc.ppq);

    for (const auto& trk : encodedTracks) {
        fileBytes.insert(fileBytes.end(), {'M', 'T', 'r', 'k'});
        writeBE32(fileBytes, static_cast<uint32_t>(trk.size()));
        fileBytes.insert(fileBytes.end(), trk.begin(), trk.end());
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    out.write(reinterpret_cast<const char*>(fileBytes.data()),
              static_cast<std::streamsize>(fileBytes.size()));
    return out.good();
}

} // namespace atlas::midi
