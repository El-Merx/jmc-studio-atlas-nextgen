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

#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <fstream>
#include <iomanip>
#include <iostream>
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

void printUsage() {
    std::cout << "JMC Studio ATLAS — Stage 1 Native Audio Diagnostic Tool (Windows x64 / Portable)\n"
              << "Uso:\n"
              << "  atlas_stage1_diag --list\n"
              << "  atlas_stage1_diag --backend <asio|wasapi-shared|wasapi-exclusive|sim>\n"
              << "                    [--device <nombre_o_clsid>] [--in-device <nombre>] [--out-device <nombre>]\n"
              << "                    [--sr <44100|48000|96000>] [--buffer <32|64|128|256|512>]\n"
              << "                    [--in-ch <0,1,...>] [--out-ch <0,1>]\n"
              << "                    [--mode <probe|loopback|monitor|record|overdub|stress>]\n"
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
        std::cout << "  (Ningun driver ASIO detectado en este sistema)\n";
    }
    for (size_t i = 0; i < asioDevs.size(); ++i) {
        const auto& d = asioDevs[i];
        std::cout << "  [" << i << "] " << d.name << "\n"
                  << "      ID/CLSID : " << d.id << "\n"
                  << "      Canales  : " << d.maxInputChannels << " IN / " << d.maxOutputChannels << " OUT\n"
                  << "      Buffer   : min=" << d.minBufferSize << " pref=" << d.preferredBufferSize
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
            const size_t lim = std::min<size_t>(d.inputChannelNames.size(), 8);
            for (size_t k = 0; k < lim; ++k) {
                if (k > 0) std::cout << ", ";
                std::cout << k << ":" << d.inputChannelNames[k];
            }
            if (d.inputChannelNames.size() > lim) {
                std::cout << " ... (+" << (d.inputChannelNames.size() - lim) << " mas)";
            }
            std::cout << "\n";
        }
    }

    std::cout << "\n=== DISPOSITIVOS WASAPI ===\n";
    const auto wasapiDevs = wasapiShared.enumerateDevices();
    if (wasapiDevs.empty()) {
        std::cout << "  (Ningun dispositivo WASAPI detectado en este sistema)\n";
    }
    for (size_t i = 0; i < wasapiDevs.size(); ++i) {
        const auto& d = wasapiDevs[i];
        std::cout << "  [" << i << "] " << d.name << " ("
                  << d.maxInputChannels << " IN / " << d.maxOutputChannels << " OUT)\n";
    }

    std::cout << "\n=== BACKEND DE VERIFICACION PORTABLE ===\n";
    for (const auto& d : sim.enumerateDevices()) {
        std::cout << "  [sim] " << d.name << " (" << d.maxInputChannels << " IN / " << d.maxOutputChannels << " OUT)\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    using namespace atlas;

    std::signal(SIGINT, handleSignal);

    bool listOnly = false;
    bool openPanel = false;
    std::string backendName = "asio";
    std::string deviceId;
    std::string inDeviceId;
    std::string outDeviceId;
    std::string mode = "probe";
    std::string reportPath = "atlas_stage1_report.txt";
    SampleRate sampleRate = 48000.0;
    BufferSize bufferSize = 128;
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
            mode = nextArg();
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

    std::unique_ptr<audio::IAudioBackend> backend;
    if (backendName == "asio") {
        backend = std::make_unique<audio::AsioBackend>();
    } else if (backendName == "wasapi-shared") {
        backend = std::make_unique<audio::WasapiBackend>(false);
    } else if (backendName == "wasapi-exclusive") {
        backend = std::make_unique<audio::WasapiBackend>(true);
    } else if (backendName == "sim") {
        backend = std::make_unique<audio::LoopbackSimBackend>(64, 64, true);
    } else {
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

    core::SampleClock clock;
    core::RtTelemetry telemetry;
    core::Metronome metronome;
    core::MultitrackRecorder recorder(48000 * 8);
    core::ResourceMonitor resMon;
    audio::LoopbackLatencyMeasurer measurer;
    graph::AudioGraph graph;

    // Configure unified audio graph (1 track per selected input channel for monitoring/overdub)
    for (size_t i = 0; i < inChannels.size(); ++i) {
        const size_t tid = graph.addTrack("Input Ch " + std::to_string(inChannels[i] + 1));
        graph.track(tid).inputChannelOffset = static_cast<ChannelCount>(i);
        graph.track(tid).inputMonitoring = (mode == "monitor" || mode == "record" || mode == "overdub");
        graph.track(tid).gainLinear = 1.0f / std::max(1.0f, std::sqrt(static_cast<float>(inChannels.size())));
    }
    graph.prepare(sampleRate, bufferSize);
    graph.reset();

    core::TempoMap tempoMap;
    tempoMap.setInitial(bpm, 4, 4);
    metronome.setTempoMap(tempoMap);
    metronome.prepare(sampleRate);
    metronome.setEnabled(mode == "record" || mode == "overdub");
    metronome.setGain(0.45f);

    if (mode == "record" || mode == "overdub") {
        metronome.startCountIn(countInBars, 0);
    }
    if (mode == "loopback") {
        measurer.arm(sampleRate, 0.20f, static_cast<uint32_t>(sampleRate));
    }

    std::atomic<bool> recordingStarted{false};
    const uint64_t budgetUs = static_cast<uint64_t>((1e6 * bufferSize) / sampleRate);

    auto rtCallback = [&](const dsp::AudioBuffer& in, dsp::AudioBuffer& out, BufferSize n) {
        const auto t0 = std::chrono::steady_clock::now();

        if (mode == "loopback") {
            measurer.processRT(in, out, n);
        } else {
            const SamplePos pos = clock.position();
            if (metronome.isInCountIn()) {
                out.clear(n);
                metronome.processRT(pos, out, n);
            } else {
                if ((mode == "record" || mode == "overdub") && recordingStarted.load(std::memory_order_acquire)) {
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
        telemetry.recordCallbackDuration(durUs, budgetUs);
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
    clock.configure(actualSr, bpm, 4, 4);
    graph.prepare(actualSr, actualBuf);
    metronome.prepare(actualSr);

    const auto lat = backend->latencyBreakdown(graph.totalGraphLatencySamples());
    std::cout << std::fixed << std::setprecision(3);
    std::cout << "=================================================================\n"
              << " JMC Studio ATLAS — Diagnostico Etapa 1 (" << mode << ")\n"
              << "=================================================================\n"
              << "Backend          : " << backend->backendName() << "\n"
              << "Sample Rate      : " << actualSr << " Hz\n"
              << "Buffer Activo    : " << actualBuf << " muestras (" << (1000.0 * actualBuf / actualSr) << " ms)\n"
              << "Driver In / Out  : " << lat.driverInputSamples << " / " << lat.driverOutputSamples
              << " muestras (" << lat.driverRoundTripMs() << " ms)\n"
              << "Engine Buffer    : " << lat.engineBufferSamples << " muestras (" << lat.engineMs() << " ms)\n"
              << "Plugin PDC       : " << lat.pluginPdcSamples << " muestras (" << lat.pluginPdcMs() << " ms)\n"
              << "Latencia Total   : " << lat.totalRoundTripSamples() << " muestras (" << lat.totalRoundTripMs() << " ms)\n\n";

    if (mode == "probe") {
        backend->close();
        return 0;
    }

    if (mode == "record" || mode == "overdub") {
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
            std::cerr << "ERROR: No se pudieron abrir los archivos WAV de grabacion.\n";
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
    std::cout << "Ejecutando modo '" << mode << "' durante " << durationSec
              << " s (Ctrl+C para detener antes)...\n";

    while (!g_stopRequested.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - runStart).count();
        if (mode == "loopback" && measurer.isFinished()) {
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

    std::ostringstream summary;
    summary << std::fixed << std::setprecision(3);
    summary << "=== RESULTADOS DIAGNOSTICO ETAPA 1 ===\n"
            << "Backend          : " << backend->backendName() << "\n"
            << "Modo             : " << mode << "\n"
            << "SampleRate       : " << actualSr << " Hz\n"
            << "BufferSize       : " << actualBuf << " muestras\n"
            << "Latencia Driver  : " << (lat.driverInputSamples + lat.driverOutputSamples)
            << " muestras (" << lat.driverRoundTripMs() << " ms)\n"
            << "Callbacks RT     : " << telemetry.callbackCount.load() << "\n"
            << "XRuns            : " << telemetry.xrunCount.load() << "\n"
            << "Clipping Samples : " << telemetry.clippingSampleCount.load() << "\n"
            << "Disk Drops       : " << telemetry.diskDropSampleCount.load() << "\n"
            << "Callback Min/Avg/P99/Max (us): "
            << (telemetry.callbackCount.load() > 0 ? telemetry.minCallbackUs.load() : 0) << " / "
            << telemetry.avgCallbackUs() << " / "
            << telemetry.percentileCallbackUs(0.99) << " / "
            << telemetry.maxCallbackUs.load() << " (budget: " << budgetUs << " us)\n"
            << "DSP Load Avg     : " << telemetry.dspLoadPercent() << " %\n"
            << "RAM Residente    : " << resSnap.residentMemoryMB << " MB (Peak: " << resSnap.peakMemoryMB << " MB)\n"
            << "CPU Proceso      : " << resSnap.processCpuPercent << " %\n";

    if (mode == "loopback") {
        const auto lb = measurer.result();
        summary << "Loopback Detect  : " << (lb.detected ? "SI" : "NO") << "\n";
        if (lb.detected) {
            const int64_t diff = static_cast<int64_t>(lb.measuredRoundTripSamples) -
                                 static_cast<int64_t>(lat.totalRoundTripSamples());
            summary << "Loopback Medido  : " << lb.measuredRoundTripSamples << " muestras ("
                    << lb.measuredRoundTripMs << " ms, pico=" << lb.detectedPeakAmplitude << ")\n"
                    << "Delta vs Driver  : " << diff << " muestras (compensacion fisica adicional)\n";
        }
    }

    if (!takes.empty()) {
        summary << "Tomas Grabadas   : " << takes.size() << "\n";
        for (const auto& t : takes) {
            summary << "  - " << t.wavPath << " | frames=" << t.framesWritten
                    << " | drops=" << t.droppedSamples
                    << " | comp=" << t.latencyCompensationSamples << " muestras\n";
        }
        // Render unified offline master from latency-compensated takes
        graph::AudioGraph offlineGraph;
        SamplePos maxFrames = 0;
        for (const auto& t : takes) {
            graph::AudioClip clip;
            if (core::loadRecordedTakeAsClip(t.wavPath, t.timelineStartPos, t.latencyCompensationSamples, clip)) {
                const size_t tid = offlineGraph.addTrack(t.wavPath);
                maxFrames = std::max(maxFrames, clip.lengthFrames());
                offlineGraph.track(tid).clips.push_back(std::move(clip));
            }
        }
        if (maxFrames > 0) {
            offlineGraph.prepare(actualSr, actualBuf);
            offlineGraph.renderOfflineToWav("atlas_stage1_unified_master.wav", 0, maxFrames, actualBuf);
            summary << "Master Unificado : atlas_stage1_unified_master.wav (" << maxFrames << " frames)\n";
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
