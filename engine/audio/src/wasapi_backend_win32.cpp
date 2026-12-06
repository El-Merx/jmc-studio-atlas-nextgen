#include "atlas/audio/wasapi_backend.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <audioclient.h>
#include <avrt.h>
#include <combaseapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <windows.h>
#endif

#include <algorithm>
#include <cstring>

namespace atlas::audio {

struct WasapiBackend::Impl {
    AudioStreamConfig config{};
    AudioCallback callback;
    uint32_t driverOutputSamples{0};
    uint32_t engineBufferSamples{0};
    dsp::AudioBuffer inputBuf;
    dsp::AudioBuffer outputBuf;
    std::thread renderThread;
#ifdef _WIN32
    IMMDevice* renderDevice{nullptr};
    IAudioClient* renderClient{nullptr};
    IAudioRenderClient* renderService{nullptr};
    HANDLE renderEvent{nullptr};
    UINT32 bufferFrameCount{0};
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
                                   reinterpret_cast<void**>(&enumerator)))) {
        IMMDeviceCollection* collection = nullptr;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection))) {
            UINT count = 0;
            collection->GetCount(&count);
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* dev = nullptr;
                if (SUCCEEDED(collection->Item(i, &dev))) {
                    LPWSTR devId = nullptr;
                    std::string idStr;
                    if (SUCCEEDED(dev->GetId(&devId)) && devId != nullptr) {
                        int len = WideCharToMultiByte(CP_UTF8, 0, devId, -1, nullptr, 0, nullptr, nullptr);
                        if (len > 1) {
                            idStr.resize(static_cast<size_t>(len - 1));
                            WideCharToMultiByte(CP_UTF8, 0, devId, -1, idStr.data(), len, nullptr, nullptr);
                        }
                        CoTaskMemFree(devId);
                    }

                    std::string nameStr = "WASAPI Audio Output";
                    IPropertyStore* props = nullptr;
                    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
                        PROPVARIANT varName;
                        PropVariantInit(&varName);
                        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &varName)) &&
                            varName.vt == VT_LPWSTR && varName.pwszVal != nullptr) {
                            int len = WideCharToMultiByte(CP_UTF8, 0, varName.pwszVal, -1, nullptr, 0, nullptr, nullptr);
                            if (len > 1) {
                                nameStr.resize(static_cast<size_t>(len - 1));
                                WideCharToMultiByte(CP_UTF8, 0, varName.pwszVal, -1, nameStr.data(), len, nullptr, nullptr);
                            }
                        }
                        PropVariantClear(&varName);
                        props->Release();
                    }

                    AudioDeviceInfo info;
                    info.id = idStr;
                    info.name = nameStr;
                    info.backend = type();
                    info.maxOutputChannels = 2;
                    info.supportedSampleRates = {44100.0, 48000.0, 96000.0};
                    info.isDefault = (i == 0);
                    result.push_back(std::move(info));

                    dev->Release();
                }
            }
            collection->Release();
        }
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

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr)) {
        return false;
    }

    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &impl_->renderDevice);
    enumerator->Release();
    if (FAILED(hr) || !impl_->renderDevice) {
        return false;
    }

    hr = impl_->renderDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                       reinterpret_cast<void**>(&impl_->renderClient));
    if (FAILED(hr) || !impl_->renderClient) {
        close();
        return false;
    }

    WAVEFORMATEX* mixFormat = nullptr;
    hr = impl_->renderClient->GetMixFormat(&mixFormat);
    if (FAILED(hr) || !mixFormat) {
        close();
        return false;
    }

    const AUDCLNT_SHAREMODE shareMode =
        exclusiveMode_ ? AUDCLNT_SHAREMODE_EXCLUSIVE : AUDCLNT_SHAREMODE_SHARED;
    REFERENCE_TIME hnsDuration =
        static_cast<REFERENCE_TIME>((10000000.0 * static_cast<double>(config.bufferSize)) /
                                    static_cast<double>(mixFormat->nSamplesPerSec));
    if (hnsDuration < 10000) {
        hnsDuration = 10000;
    }

    hr = impl_->renderClient->Initialize(shareMode, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                         hnsDuration, exclusiveMode_ ? hnsDuration : 0,
                                         mixFormat, nullptr);
    const double actualSampleRate = static_cast<double>(mixFormat->nSamplesPerSec);
    const ChannelCount actualChannels = mixFormat->nChannels;
    CoTaskMemFree(mixFormat);

    if (FAILED(hr)) {
        close();
        return false;
    }

    impl_->renderEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!impl_->renderEvent || FAILED(impl_->renderClient->SetEventHandle(impl_->renderEvent))) {
        close();
        return false;
    }

    if (FAILED(impl_->renderClient->GetBufferSize(&impl_->bufferFrameCount)) ||
        FAILED(impl_->renderClient->GetService(__uuidof(IAudioRenderClient),
                                               reinterpret_cast<void**>(&impl_->renderService)))) {
        close();
        return false;
    }

    REFERENCE_TIME streamLatency = 0;
    if (SUCCEEDED(impl_->renderClient->GetStreamLatency(&streamLatency))) {
        impl_->driverOutputSamples =
            static_cast<uint32_t>((static_cast<double>(streamLatency) / 10000000.0) * actualSampleRate);
    }

    impl_->config = config;
    impl_->config.sampleRate = actualSampleRate;
    impl_->config.outputChannels = actualChannels;
    impl_->engineBufferSamples = impl_->bufferFrameCount;
    impl_->callback = std::move(callback);
    impl_->inputBuf.allocate(std::max<ChannelCount>(1, config.inputChannels), impl_->bufferFrameCount);
    impl_->outputBuf.allocate(std::max<ChannelCount>(2, actualChannels), impl_->bufferFrameCount);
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
    if (FAILED(impl_->renderClient->Start())) {
        return false;
    }
    running_.store(true, std::memory_order_release);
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
            const UINT32 framesToWrite = impl_->bufferFrameCount - padding;
            if (framesToWrite == 0) {
                continue;
            }
            BYTE* dst = nullptr;
            if (SUCCEEDED(impl_->renderService->GetBuffer(framesToWrite, &dst)) && dst != nullptr) {
                impl_->inputBuf.clear(framesToWrite);
                impl_->outputBuf.clear(framesToWrite);
                impl_->callback(impl_->inputBuf, impl_->outputBuf, framesToWrite);

                float* outFloat = reinterpret_cast<float*>(dst);
                const ChannelCount ch = impl_->config.outputChannels;
                for (UINT32 i = 0; i < framesToWrite; ++i) {
                    for (ChannelCount c = 0; c < ch; ++c) {
                        const ChannelCount srcCh = c < impl_->outputBuf.channels() ? c : 0;
                        outFloat[static_cast<size_t>(i) * ch + c] = impl_->outputBuf.channelData(srcCh)[i];
                    }
                }
                impl_->renderService->ReleaseBuffer(framesToWrite, 0);
            }
        }
        if (mmcss != nullptr) {
            AvRevertMmThreadCharacteristics(mmcss);
        }
    });
    return true;
#endif
}

void WasapiBackend::stop() {
    if (running_.exchange(false, std::memory_order_acq_rel)) {
#ifdef _WIN32
        if (impl_->renderEvent) {
            SetEvent(impl_->renderEvent);
        }
        if (impl_->renderThread.joinable()) {
            impl_->renderThread.join();
        }
        if (impl_->renderClient) {
            impl_->renderClient->Stop();
        }
#endif
    }
}

void WasapiBackend::close() {
    stop();
#ifdef _WIN32
    if (impl_->renderService) {
        impl_->renderService->Release();
        impl_->renderService = nullptr;
    }
    if (impl_->renderClient) {
        impl_->renderClient->Release();
        impl_->renderClient = nullptr;
    }
    if (impl_->renderDevice) {
        impl_->renderDevice->Release();
        impl_->renderDevice = nullptr;
    }
    if (impl_->renderEvent) {
        CloseHandle(impl_->renderEvent);
        impl_->renderEvent = nullptr;
    }
#endif
    impl_->callback = nullptr;
}

LatencyBreakdown WasapiBackend::latencyBreakdown(uint32_t pluginPdcSamples) const noexcept {
    LatencyBreakdown b;
    b.driverInputSamples = 0;
    b.driverOutputSamples = impl_->driverOutputSamples;
    b.engineBufferSamples = impl_->engineBufferSamples;
    b.pluginPdcSamples = pluginPdcSamples;
    b.sampleRate = impl_->config.sampleRate;
    return b;
}

} // namespace atlas::audio
