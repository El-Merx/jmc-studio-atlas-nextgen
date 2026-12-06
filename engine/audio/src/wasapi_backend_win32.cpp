#include "atlas/audio/wasapi_backend.hpp"
#include "atlas/core/spsc_ring_buffer.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <initguid.h>
#include <combaseapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>
#endif

#include <algorithm>
#include <cstring>
#include <thread>
#include <vector>

namespace atlas::audio {

#ifdef _WIN32
namespace {

std::string wideToUtf8(const wchar_t* wstr) {
    if (!wstr) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

IMMDevice* findEndpoint(IMMDeviceEnumerator* enumerator, EDataFlow flow, const std::string& requestedId) {
    if (!enumerator) return nullptr;
    IMMDevice* dev = nullptr;
    if (!requestedId.empty()) {
        int wlen = MultiByteToWideChar(CP_UTF8, 0, requestedId.c_str(), -1, nullptr, 0);
        if (wlen > 0) {
            std::wstring wid(static_cast<size_t>(wlen), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, requestedId.c_str(), -1, wid.data(), wlen);
            if (SUCCEEDED(enumerator->GetDevice(wid.c_str(), &dev)) && dev) {
                return dev;
            }
        }
        // Fallback: substring match on friendly name
        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &col)) && col) {
            UINT count = 0;
            col->GetCount(&count);
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* cand = nullptr;
                if (SUCCEEDED(col->Item(i, &cand)) && cand) {
                    IPropertyStore* props = nullptr;
                    if (SUCCEEDED(cand->OpenPropertyStore(STGM_READ, &props)) && props) {
                        PROPVARIANT v;
                        PropVariantInit(&v);
                        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) {
                            const std::string fname = wideToUtf8(v.pwszVal);
                            if (fname.find(requestedId) != std::string::npos) {
                                PropVariantClear(&v);
                                props->Release();
                                col->Release();
                                return cand;
                            }
                        }
                        PropVariantClear(&v);
                        props->Release();
                    }
                    cand->Release();
                }
            }
            col->Release();
        }
    }
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &dev))) {
        return dev;
    }
    return nullptr;
}

} // namespace
#endif

struct WasapiBackend::Impl {
    AudioStreamConfig config{};
    AudioCallback callback;
    uint32_t driverInputSamples{0};
    uint32_t driverOutputSamples{0};
    uint32_t engineBufferSamples{0};
    ChannelCount captureHwChannels{0};
    ChannelCount renderHwChannels{2};
    dsp::AudioBuffer inputBuf;
    dsp::AudioBuffer outputBuf;
    core::SpscRingBuffer<float> captureBridge{48000 * 4};
    std::vector<float> rtCaptureInterleaved;
    std::thread renderThread;
    std::thread captureThread;
#ifdef _WIN32
    bool comInitialized{false};
    IMMDevice* renderDevice{nullptr};
    IAudioClient* renderClient{nullptr};
    IAudioRenderClient* renderService{nullptr};
    HANDLE renderEvent{nullptr};
    UINT32 renderBufferFrames{0};

    IMMDevice* captureDevice{nullptr};
    IAudioClient* captureClient{nullptr};
    IAudioCaptureClient* captureService{nullptr};
    HANDLE captureEvent{nullptr};
    UINT32 captureBufferFrames{0};
#endif
};

WasapiBackend::WasapiBackend(bool exclusiveMode)
    : impl_(std::make_unique<Impl>()), exclusiveMode_(exclusiveMode) {}

WasapiBackend::~WasapiBackend() {
    close();
}

std::vector<AudioDeviceInfo> WasapiBackend::enumerateDevices() {
    std::vector<AudioDeviceInfo> result;
#ifdef _WIN32
    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool shouldUninit = SUCCEEDED(hrInit);

    IMMDeviceEnumerator* enumerator = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&enumerator))) && enumerator) {
        auto scanFlow = [&](EDataFlow flow) {
            IMMDeviceCollection* collection = nullptr;
            if (SUCCEEDED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection)) && collection) {
                UINT count = 0;
                collection->GetCount(&count);
                for (UINT i = 0; i < count; ++i) {
                    IMMDevice* dev = nullptr;
                    if (SUCCEEDED(collection->Item(i, &dev)) && dev) {
                        LPWSTR devId = nullptr;
                        std::string idStr;
                        if (SUCCEEDED(dev->GetId(&devId)) && devId) {
                            idStr = wideToUtf8(devId);
                            CoTaskMemFree(devId);
                        }

                        std::string nameStr = (flow == eRender) ? "WASAPI Output" : "WASAPI Input";
                        IPropertyStore* props = nullptr;
                        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
                            PROPVARIANT varName;
                            PropVariantInit(&varName);
                            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &varName)) &&
                                varName.vt == VT_LPWSTR) {
                                nameStr = wideToUtf8(varName.pwszVal);
                            }
                            PropVariantClear(&varName);
                            props->Release();
                        }

                        ChannelCount ch = 2;
                        double sr = 48000.0;
                        IAudioClient* client = nullptr;
                        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                                    reinterpret_cast<void**>(&client))) && client) {
                            WAVEFORMATEX* wf = nullptr;
                            if (SUCCEEDED(client->GetMixFormat(&wf)) && wf) {
                                ch = wf->nChannels;
                                sr = static_cast<double>(wf->nSamplesPerSec);
                                CoTaskMemFree(wf);
                            }
                            client->Release();
                        }

                        AudioDeviceInfo info;
                        info.id = idStr;
                        info.name = std::string(flow == eRender ? "[OUT] " : "[IN]  ") + nameStr;
                        info.backend = type();
                        info.maxInputChannels = (flow == eCapture) ? ch : 0;
                        info.maxOutputChannels = (flow == eRender) ? ch : 0;
                        info.supportedSampleRates = {sr};
                        info.isDefault = (i == 0);
                        result.push_back(std::move(info));

                        dev->Release();
                    }
                }
                collection->Release();
            }
        };

        scanFlow(eRender);
        scanFlow(eCapture);
        enumerator->Release();
    }

    if (shouldUninit) {
        CoUninitialize();
    }
#endif
    return result;
}

bool WasapiBackend::open(const AudioStreamConfig& config, AudioCallback callback) {
    close();
#ifndef _WIN32
    (void)config;
    (void)callback;
    return false;
#else
    if (!callback) {
        return false;
    }

    impl_->comInitialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));

    IMMDeviceEnumerator* enumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&enumerator))) || !enumerator) {
        close();
        return false;
    }

    const std::string outId = !config.outputDeviceId.empty() ? config.outputDeviceId : config.deviceId;
    impl_->renderDevice = findEndpoint(enumerator, eRender, outId);
    if (!impl_->renderDevice) {
        enumerator->Release();
        close();
        return false;
    }

    if (FAILED(impl_->renderDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                             reinterpret_cast<void**>(&impl_->renderClient))) ||
        !impl_->renderClient) {
        enumerator->Release();
        close();
        return false;
    }

    WAVEFORMATEX* renderMixFmt = nullptr;
    if (FAILED(impl_->renderClient->GetMixFormat(&renderMixFmt)) || !renderMixFmt) {
        enumerator->Release();
        close();
        return false;
    }

    const AUDCLNT_SHAREMODE shareMode =
        exclusiveMode_ ? AUDCLNT_SHAREMODE_EXCLUSIVE : AUDCLNT_SHAREMODE_SHARED;
    REFERENCE_TIME hnsDuration =
        static_cast<REFERENCE_TIME>((10000000.0 * static_cast<double>(config.bufferSize)) /
                                    static_cast<double>(renderMixFmt->nSamplesPerSec));
    if (hnsDuration < 10000) hnsDuration = 10000;

    HRESULT hr = impl_->renderClient->Initialize(shareMode, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                                 hnsDuration, exclusiveMode_ ? hnsDuration : 0,
                                                 renderMixFmt, nullptr);
    actualSampleRate_ = static_cast<double>(renderMixFmt->nSamplesPerSec);
    impl_->renderHwChannels = renderMixFmt->nChannels;
    CoTaskMemFree(renderMixFmt);

    if (FAILED(hr)) {
        enumerator->Release();
        close();
        return false;
    }

    impl_->renderEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!impl_->renderEvent ||
        FAILED(impl_->renderClient->SetEventHandle(impl_->renderEvent)) ||
        FAILED(impl_->renderClient->GetBufferSize(&impl_->renderBufferFrames)) ||
        FAILED(impl_->renderClient->GetService(__uuidof(IAudioRenderClient),
                                               reinterpret_cast<void**>(&impl_->renderService)))) {
        enumerator->Release();
        close();
        return false;
    }

    REFERENCE_TIME outLat = 0;
    if (SUCCEEDED(impl_->renderClient->GetStreamLatency(&outLat))) {
        impl_->driverOutputSamples =
            static_cast<uint32_t>((static_cast<double>(outLat) / 10000000.0) * actualSampleRate_);
    }

    // Optional full-duplex capture endpoint (enabled when inputChannels > 0)
    impl_->captureHwChannels = 0;
    if (config.inputChannels > 0 || !config.selectedInputChannels.empty()) {
        impl_->captureDevice = findEndpoint(enumerator, eCapture, config.inputDeviceId);
        if (impl_->captureDevice &&
            SUCCEEDED(impl_->captureDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                                     reinterpret_cast<void**>(&impl_->captureClient))) &&
            impl_->captureClient) {
            WAVEFORMATEX* capFmt = nullptr;
            if (SUCCEEDED(impl_->captureClient->GetMixFormat(&capFmt)) && capFmt) {
                if (SUCCEEDED(impl_->captureClient->Initialize(shareMode, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                                               hnsDuration, exclusiveMode_ ? hnsDuration : 0,
                                                               capFmt, nullptr))) {
                    impl_->captureEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                    if (impl_->captureEvent &&
                        SUCCEEDED(impl_->captureClient->SetEventHandle(impl_->captureEvent)) &&
                        SUCCEEDED(impl_->captureClient->GetBufferSize(&impl_->captureBufferFrames)) &&
                        SUCCEEDED(impl_->captureClient->GetService(__uuidof(IAudioCaptureClient),
                                                                   reinterpret_cast<void**>(&impl_->captureService)))) {
                        impl_->captureHwChannels = capFmt->nChannels;
                        REFERENCE_TIME inLat = 0;
                        if (SUCCEEDED(impl_->captureClient->GetStreamLatency(&inLat))) {
                            impl_->driverInputSamples =
                                static_cast<uint32_t>((static_cast<double>(inLat) / 10000000.0) * actualSampleRate_);
                        }
                    }
                }
                CoTaskMemFree(capFmt);
            }
        }
    }

    enumerator->Release();

    actualBufferSize_ = impl_->renderBufferFrames;
    impl_->engineBufferSamples = impl_->renderBufferFrames;
    impl_->config = config;
    impl_->config.sampleRate = actualSampleRate_;
    impl_->config.bufferSize = actualBufferSize_;
    impl_->config.outputChannels = impl_->renderHwChannels;
    impl_->config.inputChannels = impl_->captureHwChannels;
    impl_->callback = std::move(callback);

    const ChannelCount inCh = std::max<ChannelCount>(1, impl_->captureHwChannels);
    const ChannelCount outCh = std::max<ChannelCount>(2, impl_->renderHwChannels);
    impl_->inputBuf.allocate(inCh, actualBufferSize_);
    impl_->outputBuf.allocate(outCh, actualBufferSize_);
    impl_->rtCaptureInterleaved.assign(static_cast<size_t>(actualBufferSize_) * inCh, 0.0f);
    impl_->captureBridge.reset();
    return true;
#endif
}

bool WasapiBackend::start() {
#ifndef _WIN32
    return false;
#else
    if (!impl_->renderClient || running_.load(std::memory_order_acquire)) {
        return false;
    }
    if (impl_->captureClient) {
        impl_->captureClient->Start();
    }
    if (FAILED(impl_->renderClient->Start())) {
        if (impl_->captureClient) impl_->captureClient->Stop();
        return false;
    }

    running_.store(true, std::memory_order_release);

    if (impl_->captureClient && impl_->captureService && impl_->captureHwChannels > 0) {
        impl_->captureThread = std::thread([this]() {
            DWORD taskIndex = 0;
            HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
            const ChannelCount ch = impl_->captureHwChannels;
            while (running_.load(std::memory_order_acquire)) {
                if (WaitForSingleObject(impl_->captureEvent, 50) != WAIT_OBJECT_0) {
                    continue;
                }
                UINT32 packetFrames = 0;
                while (SUCCEEDED(impl_->captureService->GetNextPacketSize(&packetFrames)) && packetFrames > 0) {
                    BYTE* data = nullptr;
                    UINT32 numFrames = 0;
                    DWORD flags = 0;
                    if (SUCCEEDED(impl_->captureService->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr))) {
                        if (data && !(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                            impl_->captureBridge.push(reinterpret_cast<const float*>(data),
                                                      static_cast<size_t>(numFrames) * ch);
                        }
                        impl_->captureService->ReleaseBuffer(numFrames);
                    }
                }
            }
            if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        });
    }

    impl_->renderThread = std::thread([this]() {
        DWORD taskIndex = 0;
        HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        while (running_.load(std::memory_order_acquire)) {
            if (WaitForSingleObject(impl_->renderEvent, 50) != WAIT_OBJECT_0) {
                continue;
            }
            UINT32 padding = 0;
            if (!exclusiveMode_) {
                if (FAILED(impl_->renderClient->GetCurrentPadding(&padding))) {
                    continue;
                }
            }
            const UINT32 framesToWrite = impl_->renderBufferFrames - padding;
            if (framesToWrite == 0) {
                continue;
            }
            BYTE* dst = nullptr;
            if (SUCCEEDED(impl_->renderService->GetBuffer(framesToWrite, &dst)) && dst != nullptr) {
                impl_->inputBuf.clear(framesToWrite);
                if (impl_->captureHwChannels > 0) {
                    const size_t wanted = static_cast<size_t>(framesToWrite) * impl_->captureHwChannels;
                    const size_t capped = std::min(wanted, impl_->rtCaptureInterleaved.size());
                    const size_t got = impl_->captureBridge.pop(impl_->rtCaptureInterleaved.data(), capped);
                    const size_t gotFrames = got / impl_->captureHwChannels;
                    for (size_t i = 0; i < gotFrames; ++i) {
                        for (ChannelCount c = 0; c < impl_->captureHwChannels; ++c) {
                            impl_->inputBuf.channelData(c)[i] =
                                impl_->rtCaptureInterleaved[i * impl_->captureHwChannels + c];
                        }
                    }
                }

                impl_->outputBuf.clear(framesToWrite);
                impl_->callback(impl_->inputBuf, impl_->outputBuf, framesToWrite);

                float* outFloat = reinterpret_cast<float*>(dst);
                const ChannelCount ch = impl_->renderHwChannels;
                for (UINT32 i = 0; i < framesToWrite; ++i) {
                    for (ChannelCount c = 0; c < ch; ++c) {
                        const ChannelCount srcCh = c < impl_->outputBuf.channels() ? c : 0;
                        outFloat[static_cast<size_t>(i) * ch + c] = impl_->outputBuf.channelData(srcCh)[i];
                    }
                }
                impl_->renderService->ReleaseBuffer(framesToWrite, 0);
            }
        }
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    });
    return true;
#endif
}

void WasapiBackend::stop() {
    if (running_.exchange(false, std::memory_order_acq_rel)) {
#ifdef _WIN32
        if (impl_->renderEvent) SetEvent(impl_->renderEvent);
        if (impl_->captureEvent) SetEvent(impl_->captureEvent);
        if (impl_->renderThread.joinable()) impl_->renderThread.join();
        if (impl_->captureThread.joinable()) impl_->captureThread.join();
        if (impl_->renderClient) impl_->renderClient->Stop();
        if (impl_->captureClient) impl_->captureClient->Stop();
#endif
    }
}

void WasapiBackend::close() {
    stop();
#ifdef _WIN32
    auto safeRelease = [](auto*& ptr) {
        if (ptr) {
            ptr->Release();
            ptr = nullptr;
        }
    };
    safeRelease(impl_->renderService);
    safeRelease(impl_->renderClient);
    safeRelease(impl_->renderDevice);
    safeRelease(impl_->captureService);
    safeRelease(impl_->captureClient);
    safeRelease(impl_->captureDevice);
    if (impl_->renderEvent) {
        CloseHandle(impl_->renderEvent);
        impl_->renderEvent = nullptr;
    }
    if (impl_->captureEvent) {
        CloseHandle(impl_->captureEvent);
        impl_->captureEvent = nullptr;
    }
    if (impl_->comInitialized) {
        CoUninitialize();
        impl_->comInitialized = false;
    }
#endif
    impl_->callback = nullptr;
}

LatencyBreakdown WasapiBackend::latencyBreakdown(uint32_t pluginPdcSamples) const noexcept {
    LatencyBreakdown b;
    b.driverInputSamples = impl_->driverInputSamples;
    b.driverOutputSamples = impl_->driverOutputSamples;
    b.engineBufferSamples = impl_->engineBufferSamples;
    b.pluginPdcSamples = pluginPdcSamples;
    b.sampleRate = actualSampleRate_ > 0.0 ? actualSampleRate_ : impl_->config.sampleRate;
    return b;
}

} // namespace atlas::audio
