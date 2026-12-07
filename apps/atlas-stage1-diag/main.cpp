#include "atlas/audio/asio_backend.hpp"
#include "atlas/audio/loopback_measurer.hpp"
#include "atlas/audio/loopback_sim_backend.hpp"
#include "atlas/audio/wasapi_backend.hpp"
#include "atlas/core/metronome.hpp"
#include "atlas/core/multitrack_recorder.hpp"
#include "atlas/core/resource_monitor.hpp"
#include "atlas/core/rt_telemetry.hpp"
#include "atlas/core/sample_clock.hpp"
#include "atlas/core/wav_reader.hpp"
#include "atlas/dsp/processor.hpp"
#include "atlas/graph/audio_graph.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_stopRequested{false};

void handleSignal(int) {
    g_stopRequested.store(true, std::memory_order_release);
}

enum class DiagMode {
    Probe,
    Loopback,
    Monitor,
    Record,
    Overdub,
    ChannelIsolation,
    Stress,
    Recovery
};

DiagMode parseMode(const std::string& s) {
    if (s == "probe") return DiagMode::Probe;
    if (s == "loopback") return DiagMode::Loopback;
    if (s == "monitor") return DiagMode::Monitor;
    if (s == "record") return DiagMode::Record;
    if (s == "overdub") return DiagMode::Overdub;
    if (s == "channel-isolation") return DiagMode::ChannelIsolation;
    if (s == "stress") return DiagMode::Stress;
    if (s == "recovery") return DiagMode::Recovery;
    return DiagMode::Probe;
}

std::vector<atlas::ChannelCount> parseChannelList(const std::string& csv) {
    std::vector<atlas::ChannelCount> out;
    std::stringstream ss(csv);
    std::string item;
    while (std::getline(ss, item, ',')) {
        if (!item.empty()) {
            out.push_back(static_cast<atlas::ChannelCount>(std::stoul(item)));
        }
    }
    return out;
}

double linearToDbfs(double amp) {
    return amp > 1e-9 ? 20.0 * std::log10(amp) : -180.0;
}

void printUsage() {
    std::cout << "JMC Studio ATLAS — Diagnóstico Nativo de Audio Etapa 1 (Windows x64 / Portable)\n"
              << "Uso:\n"
              << "  atlas_stage1_diag --list\n"
              << "  atlas_stage1_diag --backend <asio|wasapi-shared|wasapi-exclusive|sim>\n"
              << "                    [--device <nombre_o_clsid>] [--in-device <nombre>] [--out-device <nombre>]\n"
              << "                    [--sr <44100|48000|96000>] [--buffer <32|64|128|256|512|1024>] (defecto: 256)\n"
              << "                    [--in-ch <0,1,...>] [--out-ch <0,1>]\n"
              << "                    [--mode <probe|loopback|monitor|record|overdub|channel-isolation|stress|recovery>]\n"
              << "                    [--duration <segundos>] [--bpm <120>] [--count-in <barras>]\n"
              << "                    [--control-panel] [--report <archivo.txt>]\n";
}

void printDevices() {
    atlas::audio::AsioBackend asio;
    atlas::audio::WasapiBackend wasapiShared(false);
    atlas::audio::LoopbackSimBackend sim;

    std::cout << "=== DRIVERS ASIO ===\n";
    const auto asioDevs = asio.enumerateDevices();
    if (asioDevs.empty()) {
        std::cout << "  (Ningún driver ASIO detectado en este sistema)\n";
    }
    for (size_t i = 0; i < asioDevs.size(); ++i) {
        const auto& d = asioDevs[i];
        std::cout << "  [" << i << "] " << d.name << "\n"
                  << "      ID/CLSID : " << d.id << "\n"
                  << "      Canales  : " << d.maxInputChannels << " IN / " << d.maxOutputChannels << " OUT\n"
                  << "      Búfer    : min=" << d.minBufferSize << " pref=" << d.preferredBufferSize
                  << " max=" << d.maxBufferSize << " muestras\n";
        if (!d.supportedSampleRates.empty()) {
            std::cout << "      SampleR  : ";
            for (size_t k = 0; k < d.supportedSampleRates.size(); ++k) {
                if (k > 0) std::cout << ", ";
                std::cout << static_cast<int>(d.supportedSampleRates[k]) << " Hz";
            }
            std::cout << "\n";
        }
        if (!d.inputChannelNames.empty()) {
            std::cout << "      Entradas : ";
            const size_t lim = std::min<size_t>(d.inputChannelNames.size(), 10);
            for (size_t k = 0; k < lim; ++k) {
                if (k > 0) std::cout << ", ";
                std::cout << k << ":" << d.inputChannelNames[k];
            }
            if (d.inputChannelNames.size() > lim) {
                std::cout << " ... (+" << (d.inputChannelNames.size() - lim) << " más)";
            }
            std::cout << "\n";
        }
    }

    std::cout << "\n=== DISPOSITIVOS WASAPI ===\n";
    const auto wasapiDevs = wasapiShared.enumerateDevices();
    if (wasapiDevs.empty()) {
        std::cout << "  (Ningún dispositivo WASAPI detectado en este sistema)\n";
    }
    for (size_t i = 0; i < wasapiDevs.size(); ++i) {
        const auto& d = wasapiDevs[i];
        std::cout << "  [" << i << "] " << d.name << " ("
                  << d.maxInputChannels << " IN / " << d.maxOutputChannels << " OUT)\n";
    }

    std::cout << "\n=== BACKEND DE VERIFICACIÓN PORTABLE ===\n";
    for (const auto& d : sim.enumerateDevices()) {
        std::cout << "  [sim] " << d.name << " (" << d.maxInputChannels << " IN / " << d.maxOutputChannels << " OUT)\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    using namespace atlas;

#ifdef _WIN32
    // Directive 10: Fix Windows console UTF-8 encoding for accents and µs symbol
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif

    std::signal(SIGINT, handleSignal);

    bool listOnly = false;
    bool openPanel = false;
    std::string backendName = "asio";
    std::string deviceId;
    std::string inDeviceId;
    std::string outDeviceId;
    std::string modeStr = "probe";
    std::string reportPath = "atlas_stage1_report.txt";
    SampleRate sampleRate = 48000.0;
    // Directive 2: 256 samples recommended initial default (512 for heavy mixing; manual override preserved)
    BufferSize bufferSize = audio::kRecommendedDefaultBufferSize;
    double durationSec = 10.0;
    double bpm = 120.0;
    uint32_t countInBars = 1;
    std::vector<ChannelCount> inChannels = {0, 1};
    std::vector<ChannelCount> outChannels = {0, 1};

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto nextArg = [&]() -> std::string {
            return (i + 1 < argc) ? std::string(argv[++i]) : std::string();
        };
        if (arg == "--help" || arg == "-h") {
            printUsage();
            return 0;
        } else if (arg == "--list") {
            listOnly = true;
        } else if (arg == "--control-panel") {
            openPanel = true;
        } else if (arg == "--backend") {
            backendName = nextArg();
        } else if (arg == "--device") {
            deviceId = nextArg();
        } else if (arg == "--in-device") {
            inDeviceId = nextArg();
        } else if (arg == "--out-device") {
            outDeviceId = nextArg();
        } else if (arg == "--sr") {
            sampleRate = std::stod(nextArg());
        } else if (arg == "--buffer") {
            bufferSize = static_cast<BufferSize>(std::stoul(nextArg()));
        } else if (arg == "--in-ch") {
            inChannels = parseChannelList(nextArg());
        } else if (arg == "--out-ch") {
            outChannels = parseChannelList(nextArg());
        } else if (arg == "--mode") {
            modeStr = nextArg();
        } else if (arg == "--duration") {
            durationSec = std::stod(nextArg());
        } else if (arg == "--bpm") {
            bpm = std::stod(nextArg());
        } else if (arg == "--count-in") {
            countInBars = static_cast<uint32_t>(std::stoul(nextArg()));
        } else if (arg == "--report") {
            reportPath = nextArg();
        }
    }

    if (listOnly) {
        printDevices();
        return 0;
    }

    const DiagMode mode = parseMode(modeStr);

    auto createBackend = [&]() -> std::unique_ptr<audio::IAudioBackend> {
        if (backendName == "asio") return std::make_unique<audio::AsioBackend>();
        if (backendName == "wasapi-shared") return std::make_unique<audio::WasapiBackend>(false);
        if (backendName == "wasapi-exclusive") return std::make_unique<audio::WasapiBackend>(true);
        if (backendName == "sim") return std::make_unique<audio::LoopbackSimBackend>(64, 64, true);
        return nullptr;
    };

    auto backend = createBackend();
    if (!backend) {
        std::cerr << "Backend no reconocido: " << backendName << "\n";
        printUsage();
        return 1;
    }

    audio::AudioStreamConfig cfg;
    cfg.deviceId = deviceId;
    cfg.inputDeviceId = inDeviceId;
    cfg.outputDeviceId = outDeviceId;
    cfg.sampleRate = sampleRate;
    cfg.bufferSize = bufferSize;
    cfg.inputChannels = static_cast<ChannelCount>(inChannels.size());
    cfg.outputChannels = static_cast<ChannelCount>(outChannels.size());
    cfg.selectedInputChannels = inChannels;
    cfg.selectedOutputChannels = outChannels;
    cfg.exclusiveMode = (backendName == "wasapi-exclusive");

    // Special mode: device recovery & repeated open/start/stop/close verification (Directive 8)
    if (mode == DiagMode::Recovery) {
        std::ostringstream recSummary;
        recSummary << "=== DIAGNÓSTICO DE RECUPERACIÓN DE DISPOSITIVO ===\n"
                   << "Backend : " << backend->backendName() << "\n";
        int passedCycles = 0;
        constexpr int kCycles = 3;
        for (int c = 1; c <= kCycles; ++c) {
            core::RtTelemetry cycleTel;
            auto noopCb = [&](const dsp::AudioBuffer&, dsp::AudioBuffer& out, BufferSize n) {
                const auto t0 = std::chrono::steady_clock::now();
                out.clear(n);
                const auto t1 = std::chrono::steady_clock::now();
                const uint64_t durUs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
                cycleTel.recordCallbackDuration(durUs, static_cast<uint64_t>((1e6 * n) / sampleRate));
            };
            const bool opened = backend->open(cfg, noopCb);
            const bool started = opened && backend->start();
            if (started) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                backend->stop();
                backend->close();
                ++passedCycles;
            } else {
                backend->close();
            }
            recSummary << "  Ciclo " << c << "/" << kCycles << ": open=" << (opened ? "OK" : "FAIL")
                       << " start=" << (started ? "OK" : "FAIL")
                       << " callbacks=" << cycleTel.callbackCount.load()
                       << " xruns=" << cycleTel.xrunCount.load()
                       << " resetReq=" << (backend->hasResetRequest() ? "SI" : "NO") << "\n";
        }
        recSummary << "Resultado: " << passedCycles << "/" << kCycles << " ciclos completados.\n";
        std::cout << recSummary.str();
        std::ofstream rf(reportPath, std::ios::trunc);
        if (rf.is_open()) rf << recSummary.str();
        return passedCycles == kCycles ? 0 : 1;
    }

    core::SampleClock clock;
    core::RtTelemetry telemetry;
    core::Metronome metronome;
    core::MultitrackRecorder recorder(48000 * 8);
    core::ResourceMonitor resMon;
    audio::LoopbackLatencyMeasurer measurer;
    graph::AudioGraph graph;

    const bool isRecordLike =
        (mode == DiagMode::Record || mode == DiagMode::Overdub || mode == DiagMode::ChannelIsolation);
    const bool isMonitorEnabled =
        (mode == DiagMode::Monitor || mode == DiagMode::Record || mode == DiagMode::Overdub);

    for (size_t i = 0; i < inChannels.size(); ++i) {
        const size_t tid = graph.addTrack("Input Ch " + std::to_string(inChannels[i] + 1));
        graph.track(tid).inputChannelOffset = static_cast<ChannelCount>(i);
        graph.track(tid).inputMonitoring = isMonitorEnabled;
        graph.track(tid).gainLinear = 1.0f / std::max(1.0f, std::sqrt(static_cast<float>(inChannels.size())));
    }

    // In overdub mode, add a reference playback track with crisp impulses every 1 second
    if (mode == DiagMode::Overdub) {
        const size_t refTrack = graph.addTrack("Reference Overdub Guide");
        graph::AudioClip refClip;
        refClip.timelineStart = 0;
        refClip.channels = 2;
        const SamplePos refFrames = static_cast<SamplePos>(sampleRate * (durationSec + 2.0));
        refClip.samples.assign(2, std::vector<float>(static_cast<size_t>(refFrames), 0.0f));
        const SamplePos step = static_cast<SamplePos>(sampleRate);
        for (SamplePos p = step / 2; p < refFrames; p += step) {
            refClip.samples[0][static_cast<size_t>(p)] = 0.6f;
            refClip.samples[1][static_cast<size_t>(p)] = 0.6f;
        }
        graph.track(refTrack).clips.push_back(std::move(refClip));
        graph.track(refTrack).inputMonitoring = false;
    }

    graph.prepare(sampleRate, bufferSize);
    graph.reset();

    core::TempoMap tempoMap;
    tempoMap.setInitial(bpm, 4, 4);
    metronome.setTempoMap(tempoMap);
    metronome.prepare(sampleRate);
    metronome.setEnabled(mode == DiagMode::Record || mode == DiagMode::Overdub);
    metronome.setGain(0.45f);

    if (mode == DiagMode::Loopback) {
        measurer.arm(sampleRate, 0.20f, static_cast<uint32_t>(sampleRate));
    }

    std::atomic<bool> recordingStarted{false};
    std::atomic<uint64_t> activeBudgetUs{static_cast<uint64_t>((1e6 * bufferSize) / sampleRate)};

    auto rtCallback = [&](const dsp::AudioBuffer& in, dsp::AudioBuffer& out, BufferSize n) {
        const auto t0 = std::chrono::steady_clock::now();

        if (mode == DiagMode::Loopback) {
            measurer.processRT(in, out, n);
        } else {
            const SamplePos pos = clock.position();
            if (metronome.isInCountIn()) {
                out.clear(n);
                graph.setMonitorOnly(true);
                graph.processBlock(pos, &in, out, n, &telemetry);
                graph.setMonitorOnly(false);
                metronome.processRT(pos, out, n);
            } else {
                if (isRecordLike && recordingStarted.load(std::memory_order_acquire)) {
                    const size_t dropped = recorder.pushInputsRT(in, n);
                    if (dropped > 0) {
                        telemetry.diskDropSampleCount.fetch_add(dropped, std::memory_order_relaxed);
                    }
                }
                graph.processBlock(pos, &in, out, n, &telemetry);
                if (metronome.isEnabled()) {
                    metronome.processRT(pos, out, n);
                }
                clock.advance(n);
            }
        }

        const auto t1 = std::chrono::steady_clock::now();
        const uint64_t durUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        telemetry.recordCallbackDuration(durUs, activeBudgetUs.load(std::memory_order_relaxed));
    };

    if (!backend->open(cfg, rtCallback)) {
        std::cerr << "ERROR: No se pudo abrir el backend " << backend->backendName() << "\n";
        if (auto* asioPtr = dynamic_cast<audio::AsioBackend*>(backend.get())) {
            std::cerr << "Detalle ASIO: " << asioPtr->lastError() << "\n";
        }
        return 1;
    }

    if (openPanel) {
        std::cout << "Abriendo panel de control del driver...\n";
        backend->openControlPanel();
    }

    const SampleRate actualSr = backend->actualSampleRate() > 0.0 ? backend->actualSampleRate() : sampleRate;
    const BufferSize actualBuf = backend->actualBufferSize() > 0 ? backend->actualBufferSize() : bufferSize;
    const uint64_t actualBudgetUs = static_cast<uint64_t>((1e6 * actualBuf) / actualSr);
    activeBudgetUs.store(actualBudgetUs, std::memory_order_release);

    clock.configure(actualSr, bpm, 4, 4);
    graph.prepare(actualSr, actualBuf);
    metronome.prepare(actualSr);
    if ((mode == DiagMode::Record || mode == DiagMode::Overdub) && countInBars > 0) {
        metronome.startCountIn(countInBars, 0);
    }

    const auto lat = backend->latencyBreakdown(graph.totalGraphLatencySamples());
    std::cout << std::fixed << std::setprecision(3);
    std::cout << "=================================================================\n"
              << " JMC Studio ATLAS — Diagnóstico Etapa 1 (" << modeStr << ")\n"
              << "=================================================================\n"
              << "Backend                    : " << backend->backendName() << "\n"
              << "Sample Rate                : " << actualSr << " Hz\n"
              << "Búfer Activo               : " << actualBuf << " muestras ("
              << (1000.0 * actualBuf / actualSr) << " ms)\n"
              << "  [Recomendado: 256 muestras | Mezcla pesada: 512 muestras]\n"
              << "Latencia Reportada Driver  : In=" << lat.driverInputSamples
              << " + Out=" << lat.driverOutputSamples << " = "
              << (lat.driverInputSamples + lat.driverOutputSamples) << " muestras ("
              << lat.driverRoundTripMs() << " ms)\n"
              << "Latencia Búfer Motor       : " << lat.engineBufferSamples << " muestras (" << lat.engineMs() << " ms)\n"
              << "Latencia Plugin PDC        : " << lat.pluginPdcSamples << " muestras (" << lat.pluginPdcMs() << " ms)\n"
              << "Total Reportado (no loopb.): " << lat.totalRoundTripSamples() << " muestras ("
              << lat.totalRoundTripMs() << " ms)\n\n";

    if (mode == DiagMode::Probe) {
        backend->close();
        return 0;
    }

    if (isRecordLike) {
        std::vector<core::ArmedTrackSpec> armed;
        for (size_t i = 0; i < inChannels.size(); ++i) {
            core::ArmedTrackSpec spec;
            spec.trackIndex = i;
            spec.wavPath = "atlas_take_ch" + std::to_string(inChannels[i] + 1) + ".wav";
            spec.inputChannelStart = static_cast<ChannelCount>(i);
            spec.channelCount = 1;
            armed.push_back(spec);
        }
        if (!recorder.start(armed, static_cast<uint32_t>(actualSr), 0, lat.totalRoundTripSamples())) {
            std::cerr << "ERROR: No se pudieron abrir los archivos WAV de grabación.\n";
            backend->close();
            return 1;
        }
        recordingStarted.store(true, std::memory_order_release);
    }

    if (!backend->start()) {
        std::cerr << "ERROR: No se pudo iniciar el streaming de audio.\n";
        backend->close();
        return 1;
    }

    const auto runStart = std::chrono::steady_clock::now();
    std::cout << "Ejecutando modo '" << modeStr << "' durante " << durationSec
              << " s (Ctrl+C para detener antes)...\n";

    while (!g_stopRequested.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - runStart).count();
        if (mode == DiagMode::Loopback && measurer.isFinished()) {
            break;
        }
        if (elapsed >= durationSec) {
            break;
        }
    }

    backend->stop();
    const auto takes = recorder.stop();
    backend->close();

    const auto resSnap = resMon.sample();
    const uint64_t cbCount = telemetry.callbackCount.load();
    const uint64_t firstXrun = telemetry.firstXrunIndex.load();

    std::ostringstream summary;
    summary << std::fixed << std::setprecision(3);
    summary << "=== RESULTADOS DIAGNÓSTICO ETAPA 1 ===\n"
            << "Backend                    : " << backend->backendName() << "\n"
            << "Modo                       : " << modeStr << "\n"
            << "SampleRate                 : " << actualSr << " Hz\n"
            << "BufferSize                 : " << actualBuf << " muestras\n"
            << "Latencia Reportada Driver  : " << (lat.driverInputSamples + lat.driverOutputSamples)
            << " muestras (" << lat.driverRoundTripMs() << " ms) [NO es loopback físico]\n"
            << "Callbacks RT               : " << cbCount << "\n"
            << "XRuns                      : " << telemetry.xrunCount.load() << "\n"
            << "Clipping Samples           : " << telemetry.clippingSampleCount.load() << "\n"
            << "Disk Drops                 : " << telemetry.diskDropSampleCount.load() << "\n"
            << "Callback Min/Avg/P99/Max   : "
            << (cbCount > 0 ? telemetry.minCallbackUs.load() : 0) << " / "
            << telemetry.avgCallbackUs() << " / "
            << telemetry.percentileCallbackUs(0.99) << " / "
            << telemetry.maxCallbackUs.load() << " µs (presupuesto: " << actualBudgetUs << " µs)\n"
            << "Diagnóstico de Picos       : FirstCallback=" << telemetry.firstCallbackUs.load()
            << " µs | MaxCallbackIdx=#" << telemetry.maxCallbackIndex.load()
            << " | Spikes>1000µs=" << telemetry.spikesOver1msCount.load()
            << " | FirstXrunIdx="
            << (firstXrun == std::numeric_limits<uint64_t>::max() ? std::string("NINGUNO")
                                                                  : ("#" + std::to_string(firstXrun)))
            << "\n"
            << "DSP Load Avg               : " << telemetry.dspLoadPercent() << " %\n"
            << "RAM Residente              : " << resSnap.residentMemoryMB
            << " MB (Peak: " << resSnap.peakMemoryMB << " MB)\n"
            << "CPU Proceso                : " << resSnap.processCpuPercent << " %\n";

    if (mode == DiagMode::Loopback) {
        const auto lb = measurer.result();
        summary << "\n--- MEDICIÓN DE LOOPBACK FÍSICO (Cable Salida 1 -> Entrada 1) ---\n"
                << "Loopback Detectado         : " << (lb.detected ? "SI" : "NO") << "\n";
        if (lb.detected) {
            const int64_t diff = static_cast<int64_t>(lb.measuredRoundTripSamples) -
                                 static_cast<int64_t>(lat.totalRoundTripSamples());
            summary << "Latencia Medida Loopback   : " << lb.measuredRoundTripSamples << " muestras ("
                    << lb.measuredRoundTripMs << " ms, pico=" << lb.detectedPeakAmplitude << ")\n"
                    << "Latencia Reportada Driver  : " << lat.totalRoundTripSamples() << " muestras ("
                    << lat.totalRoundTripMs() << " ms)\n"
                    << "Delta Físico Real (ADC/DAC): " << diff << " muestras ("
                    << (static_cast<double>(diff) * 1000.0 / actualSr) << " ms)\n";
        }
    }

    if (!takes.empty()) {
        summary << "\n--- TOMAS GRABADAS, LECTURA WAV Y AISLAMIENTO DE CANALES ---\n";
        graph::AudioGraph offlineGraph;
        SamplePos maxFrames = 0;

        for (const auto& t : takes) {
            core::WavFileData wavData;
            const bool readable = core::readWavFloat(t.wavPath, wavData);
            double peak = 0.0;
            double sumSq = 0.0;
            size_t sampleN = 0;
            if (readable && !wavData.samples.empty()) {
                sampleN = wavData.samples[0].size();
                for (float s : wavData.samples[0]) {
                    const double a = std::fabs(static_cast<double>(s));
                    if (a > peak) peak = a;
                    sumSq += a * a;
                }
            }
            const double rms = sampleN > 0 ? std::sqrt(sumSq / static_cast<double>(sampleN)) : 0.0;

            summary << "  - " << t.wavPath << " | legible=" << (readable ? "OK" : "FAIL")
                    << " | frames=" << t.framesWritten
                    << " | drops=" << t.droppedSamples
                    << " | Peak=" << linearToDbfs(peak) << " dBFS"
                    << " | RMS=" << linearToDbfs(rms) << " dBFS"
                    << " | comp=" << t.latencyCompensationSamples << " muestras\n";

            graph::AudioClip clip;
            if (core::loadRecordedTakeAsClip(t.wavPath, t.timelineStartPos, t.latencyCompensationSamples, clip)) {
                const size_t tid = offlineGraph.addTrack(t.wavPath);
                maxFrames = std::max(maxFrames, clip.lengthFrames());
                offlineGraph.track(tid).clips.push_back(std::move(clip));
            }
        }

        if (maxFrames > 0) {
            offlineGraph.prepare(actualSr, actualBuf);
            const std::string masterPath = "atlas_stage1_unified_master.wav";
            const bool okWav = offlineGraph.renderOfflineToWav(masterPath, 0, maxFrames, actualBuf);

            // Verify RT-style block render vs offline WAV readback parity
            const auto refBuf = offlineGraph.renderOfflineToBuffer(0, maxFrames, actualBuf);
            core::WavFileData masterWav;
            double maxDiff = -1.0;
            if (okWav && core::readWavFloat(masterPath, masterWav) && masterWav.samples.size() >= 2) {
                maxDiff = 0.0;
                const size_t checkN = std::min<size_t>(static_cast<size_t>(maxFrames), masterWav.samples[0].size());
                for (size_t c = 0; c < 2; ++c) {
                    for (size_t i = 0; i < checkN; ++i) {
                        const double d = std::fabs(static_cast<double>(refBuf.channelData(static_cast<ChannelCount>(c))[i]) -
                                                   static_cast<double>(masterWav.samples[c][i]));
                        if (d > maxDiff) maxDiff = d;
                    }
                }
            }

            summary << "Máster Unificado           : " << masterPath << " (" << maxFrames << " frames, "
                    << (okWav ? "OK" : "FAIL") << ")\n"
                    << "Paridad PCM Máster WAV     : max_abs_diff=" << std::scientific << maxDiff << std::fixed << "\n";
        }
    }

    std::cout << "\n" << summary.str();

    std::ofstream reportFile(reportPath, std::ios::trunc);
    if (reportFile.is_open()) {
        reportFile << summary.str();
        std::cout << "\nReporte guardado en: " << reportPath << "\n";
    }

    return 0;
}
