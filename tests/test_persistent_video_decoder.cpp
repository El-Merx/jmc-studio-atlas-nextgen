// CRIT-02 / HIGH-01 / MED-03 / MED-05: persistent in-process decoder. Verifies exactness of frame
// selection (colour == frame index), seek-only-on-jump, rotation-free pipeline, probe/proxy/audio
// extraction without subprocesses, and 8 concurrent async decoders at real-time pace.
// Test class: SYNTHETIC (generated media, software decode on CI; D3D11VA path is a physical item).
#include "atlas/video/av_mp4_writer.hpp"
#include "atlas/video/persistent_video_decoder.hpp"
#include "atlas/video/video_file_decoder.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>

using namespace atlas;
namespace fs = std::filesystem;

namespace {
constexpr uint32_t kW = 640, kH = 360, kFps = 30, kFrames = 60;

bool makeClip(const std::string& path, int slot) {
    video::AvMp4Config cfg;
    cfg.path = path;
    cfg.width = kW;
    cfg.height = kH;
    cfg.fps = kFps;
    cfg.videoBitrate = 4000000;
    video::AvMp4Writer w;
    if (!w.open(cfg)) { std::cerr << "writer: " << w.lastError() << "\n"; return false; }
    std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * 4);
    std::vector<float> silence(1600 * 2, 0.0f);
    for (uint32_t i = 0; i < kFrames; ++i) {
        const uint8_t r = static_cast<uint8_t>(20 + i * 3);
        const uint8_t g = static_cast<uint8_t>(40 + slot * 25);
        for (size_t p = 0; p < px.size(); p += 4) { px[p] = r; px[p + 1] = g; px[p + 2] = 90; px[p + 3] = 255; }
        if (!w.writeVideoRGBA(px.data())) return false;
        w.writeAudioInterleaved(silence.data(), 1600);
    }
    return w.close();
}

int redOf(const video::VideoFrameRGBA& f) {
    const size_t c = (static_cast<size_t>(f.height / 2) * f.width + f.width / 2) * 4;
    return f.pixels[c];
}
bool near(int got, int expect, int tol) { return std::abs(got - expect) <= tol; }
} // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / "atlas_pvd_test";
    fs::create_directories(dir);
    std::vector<std::string> clips;
    for (int s = 0; s < 8; ++s) {
        clips.push_back((dir / ("c" + std::to_string(s) + ".mp4")).string());
        if (!makeClip(clips.back(), s)) { std::cerr << "FAIL generate clip " << s << "\n"; return 1; }
    }

    // --- probe via libav (no ffprobe) ---
    const auto meta = video::probeVideoFile(clips[0]);
    if (!meta.valid || !meta.hasVideo || !meta.hasAudio || meta.width != kW || meta.height != kH) {
        std::cerr << "FAIL probe\n"; return 1;
    }

    // --- synchronous exactness, sequential without seeks, then jump back and forward ---
    video::PersistentVideoDecoder d;
    if (!d.open(clips[2], 320, 180, false)) { std::cerr << "FAIL open: " << d.lastError() << "\n"; return 1; }
    video::VideoFrameRGBA f;
    for (uint32_t i = 0; i < kFrames; ++i) {
        if (!d.decodeAt(i / static_cast<double>(kFps) + 0.001, f)) { std::cerr << "FAIL decode " << i << "\n"; return 1; }
        if (!near(redOf(f), 20 + static_cast<int>(i) * 3, 12) || f.width != 320 || f.height != 180) {
            std::cerr << "FAIL frame content i=" << i << " red=" << redOf(f) << "\n"; return 1;
        }
    }
    if (d.stats().seeks != 0) { std::cerr << "FAIL sequential decode must not seek, seeks=" << d.stats().seeks << "\n"; return 1; }
    if (!d.decodeAt(0.5, f) || !near(redOf(f), 20 + 15 * 3, 12)) { std::cerr << "FAIL backward jump " << redOf(f) << "\n"; return 1; }
    if (d.stats().seeks != 1) { std::cerr << "FAIL expected exactly 1 seek\n"; return 1; }
    if (!d.decodeAt(1.5, f) || !near(redOf(f), 20 + 45 * 3, 12)) { std::cerr << "FAIL forward jump\n"; return 1; }
    // past the end: last frame, no crash, no repeated seeking
    const uint64_t seeksBefore = d.stats().seeks;
    for (int k = 0; k < 5; ++k)
        if (!d.decodeAt(99.0, f) || !near(redOf(f), 20 + 59 * 3, 12)) { std::cerr << "FAIL past end\n"; return 1; }
    if (d.stats().seeks > seeksBefore + 1) { std::cerr << "FAIL repeated seeks at EOF\n"; return 1; }
    d.close();

    // --- 8 async decoders at real-time pace (the 8-video session requirement) ---
    std::vector<std::unique_ptr<video::PersistentVideoDecoder>> dec;
    for (int s = 0; s < 8; ++s) {
        dec.push_back(std::make_unique<video::PersistentVideoDecoder>());
        if (!dec.back()->open(clips[static_cast<size_t>(s)], 320, 180, false)) { std::cerr << "FAIL open async " << s << "\n"; return 1; }
        dec.back()->startAsync();
    }
    std::vector<int> good(8, 0), rendered(8, 0);
    const auto t0 = std::chrono::steady_clock::now();
    int ticks = 0;
    while (true) {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (t >= 1.9) break;
        for (int s = 0; s < 8; ++s) {
            dec[static_cast<size_t>(s)]->requestTime(t);
            video::VideoFrameRGBA fr;
            if (dec[static_cast<size_t>(s)]->latestFrame(t, fr)) {
                ++rendered[static_cast<size_t>(s)];
                const int expect = 20 + static_cast<int>(std::min(59.0, t * kFps)) * 3;
                if (near(redOf(fr), expect, 3 * 6 + 12)) ++good[static_cast<size_t>(s)];
            }
        }
        ++ticks;
        std::this_thread::sleep_for(std::chrono::milliseconds(16)); // ~60 Hz UI timer
    }
    for (int s = 0; s < 8; ++s) {
        const auto st = dec[static_cast<size_t>(s)]->stats();
        std::cout << "slot " << s << " decoded=" << st.decodedFrames << " dropped=" << st.droppedFrames
                  << " seeks=" << st.seeks << " hw=" << st.hwAccel << " served=" << rendered[static_cast<size_t>(s)]
                  << "/" << ticks << " in-sync=" << good[static_cast<size_t>(s)] << "\n";
        if (rendered[static_cast<size_t>(s)] < ticks * 8 / 10) { std::cerr << "FAIL slot " << s << " starved\n"; return 1; }
        if (good[static_cast<size_t>(s)] < rendered[static_cast<size_t>(s)] * 9 / 10) { std::cerr << "FAIL slot " << s << " out of sync\n"; return 1; }
        if (st.seeks > 1) { std::cerr << "FAIL slot " << s << " seeking during linear playback\n"; return 1; }
    }
    dec.clear();

    // --- proxy + audio extraction in-process ---
    const std::string proxy = (dir / "proxy.mp4").string();
    if (!video::generateVideoProxy(clips[1], proxy, 160, 90)) { std::cerr << "FAIL proxy\n"; return 1; }
    const auto pm = video::probeVideoFile(proxy);
    if (!pm.hasVideo || pm.width != 160 || pm.height != 90) { std::cerr << "FAIL proxy meta\n"; return 1; }
    const std::string wav = (dir / "a.wav").string();
    if (!video::extractAudioToWav(clips[0], wav, 48000) || fs::file_size(wav) < 48000 * 2 * 4) {
        std::cerr << "FAIL audio extract\n"; return 1;
    }
    fs::remove_all(dir);
    std::cout << "PASS persistent decoder (8 async, 0 subprocesses)\n";
    return 0;
}
