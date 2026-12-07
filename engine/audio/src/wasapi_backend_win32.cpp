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
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

namespace atlas::audio {

namespace {
enum class WasapiSampleFmt {
    Float32,
    Pcm16,
    Pcm24Packed,
    Pcm24In32,
    Pcm32
};
} // namespace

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

std::string stripFlowPrefix(std::string s) {
    if (s.rfind("[OUT] ", 0) == 0) return s.substr(6);
    if (s.rfind("[IN]  ", 0) == 0) return s.substr(6);
    if (s.rfind("[IN] ", 0) == 0) return s.substr(5);
    return s;
}

bool endpointMatchesFlow(IMMDevice* dev, EDataFlow expectedFlow) {
    if (!dev) return false;
    IMMEndpoint* ep = nullptr;
    if (FAILED(dev->QueryInterface(__uuidof(IMMEndpoint), reinterpret_cast<void**>(&ep))) || !ep) {
        return true;
    }
    EDataFlow actual = eRender;
    const bool ok = SUCCEEDED(ep->GetDataFlow(&actual)) && (actual == expectedFlow);
    ep->Release();
    return ok;
}

IMMDevice* findEndpoint(IMMDeviceEnumerator* enumerator, EDataFlow flow, const std::string& rawRequestedId) {
    if (!enumerator) return nullptr;
    const std::string requestedId = stripFlowPrefix(rawRequestedId);
    IMMDevice* dev = nullptr;
    if (!requestedId.empty()) {
        int wlen = MultiByteToWideChar(CP_UTF8, 0, requestedId.c_str(), -1, nullptr, 0);
        if (wlen > 0) {
            std::wstring wid(static_cast<size_t>(wlen), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, requestedId.c_str(), -1, wid.data(), wlen);
            if (SUCCEEDED(enumerator->GetDevice(wid.c_str(), &dev)) && dev) {
                if (endpointMatchesFlow(dev, flow)) {
                    return dev;
                }
                dev->Release();
                dev = nullptr;
            }
        }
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

WasapiSampleFmt detectWaveFormat(const WAVEFORMATEX* wf) {
    if (!wf) return WasapiSampleFmt::Float32;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return WasapiSampleFmt::Float32;
    if (wf->wFormatTag == WAVE_FORMAT_PCM) {
        if (wf->wBitsPerSample == 16) return WasapiSampleFmt::Pcm16;
        if (wf->wBitsPerSample == 24) return WasapiSampleFmt::Pcm24Packed;
        if (wf->wBitsPerSample == 32) return WasapiSampleFmt::Pcm32;
    }
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
            return WasapiSampleFmt::Float32;
        }
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
            if (wf->wBitsPerSample == 16) return WasapiSampleFmt::Pcm16;
            if (wf->wBitsPerSample == 24) return WasapiSampleFmt::Pcm24Packed;
            if (wf->wBitsPerSample == 32) {
                return (ext->Samples.wValidBitsPerSample == 24) ? WasapiSampleFmt::Pcm24In32 : WasapiSampleFmt::Pcm32;
            }
        }
    }
    return WasapiSampleFmt::Float32;
}

void buildExtensibleFormat(WAVEFORMATEXTENSIBLE& wfx, uint32_t sampleRate, uint16_t channels, WasapiSampleFmt fmt) {
    std::memset(&wfx, 0, sizeof(wfx));
    wfx.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wfx.Format.nChannels = std::max<uint16_t>(1, channels);
    wfx.Format.nSamplesPerSec = sampleRate;
    wfx.Format.cbSize = 22;
    if (channels == 1) wfx.dwChannelMask = SPEAKER_FRONT_CENTER;
    else if (channels == 2) wfx.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    else wfx.dwChannelMask = 0;

    switch (fmt) {
        case WasapiSampleFmt::Float32:
            wfx.Format.wBitsPerSample = 32;
            wfx.Samples.wValidBitsPerSample = 32;
            wfx.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
            break;
        case WasapiSampleFmt::Pcm24In32:
            wfx.Format.wBitsPerSample = 32;
            wfx.Samples.wValidBitsPerSample = 24;
            wfx.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
            break;
        case WasapiSampleFmt::Pcm32:
            wfx.Format.wBitsPerSample = 32;
            wfx.Samples.wValidBitsPerSample = 32;
            wfx.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
            break;
        case WasapiSampleFmt::Pcm24Packed:
            wfx.Format.wBitsPerSample = 24;
            wfx.Samples.wValidBitsPerSample = 24;
            wfx.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
            break;
        case WasapiSampleFmt::Pcm16:
            wfx.Format.wBitsPerSample = 16;
            wfx.Samples.wValidBitsPerSample = 16;
            wfx.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
            break;
    }
    wfx.Format.nBlockAlign = static_cast<WORD>((wfx.Format.nChannels * wfx.Format.wBitsPerSample) / 8);
    wfx.Format.nAvgBytesPerSec = wfx.Format.nSamplesPerSec * wfx.Format.nBlockAlign;
}

bool negotiateExclusiveFormat(IAudioClient* client,
                              uint32_t requestedSr,
                              uint16_t requestedCh,
                              WAVEFORMATEXTENSIBLE& outWfx,
                              WasapiSampleFmt& outFmt) {
    const uint32_t rates[] = {requestedSr > 0 ? requestedSr : 48000u, 48000u, 44100u, 96000u};
    std::vector<uint16_t> chans;
    if (requestedCh > 0) chans.push_back(requestedCh);
    if (requestedCh != 2) chans.push_back(2);
    if (requestedCh != 1) chans.push_back(1);

    const WasapiSampleFmt fmts[] = {
        WasapiSampleFmt::Float32,
        WasapiSampleFmt::Pcm24In32,
        WasapiSampleFmt::Pcm32,
        WasapiSampleFmt::Pcm24Packed,
        WasapiSampleFmt::Pcm16
    };

    for (uint32_t sr : rates) {
        for (uint16_t ch : chans) {
            for (WasapiSampleFmt f : fmts) {
                WAVEFORMATEXTENSIBLE cand{};
                buildExtensibleFormat(cand, sr, ch, f);
                if (client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &cand.Format, nullptr) == S_OK) {
                    outWfx = cand;
                    outFmt = f;
                    return true;
                }
            }
        }
    }
    return false;
}

HRESULT initializeExclusiveAligned(IMMDevice* device,
                                   IAudioClient*& client,
                                   const WAVEFORMATEX* fmt,
                                   BufferSize requestedFrames) {
    REFERENCE_TIME minPeriod = 0, defPeriod = 0;
    client->GetDevicePeriod(&defPeriod, &minPeriod);
    REFERENCE_TIME hns = static_cast<REFERENCE_TIME>(
        (10000000.0 * static_cast<double>(requestedFrames)) / static_cast<double>(fmt->nSamplesPerSec) + 0.5);
    if (minPeriod > 0 && hns < minPeriod) hns = minPeriod;
    if (hns < 10000) hns = 10000;

    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                    hns, hns, fmt, nullptr);
    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        // Official Microsoft MSDN buffer-size alignment recovery sequence for Exclusive mode
        UINT32 alignedFrames = 0;
        if (SUCCEEDED(client->GetBufferSize(&alignedFrames)) && alignedFrames > 0) {
            client->Release();
            client = nullptr;
            if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(&client))) || !client) {
                return E_FAIL;
            }
            hns = static_cast<REFERENCE_TIME>(
                (10000000.0 * static_cast<double>(alignedFrames)) / static_cast<double>(fmt->nSamplesPerSec) + 0.5);
            hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                    hns, hns, fmt, nullptr);
        }
    }
    return hr;
}

void decodeInterleavedToFloat(const BYTE* src, float* dstInterleaved, UINT32 frames, ChannelCount ch, WasapiSampleFmt fmt) noexcept {
    const size_t total = static_cast<size_t>(frames) * ch;
    switch (fmt) {
        case WasapiSampleFmt::Float32:
            std::memcpy(dstInterleaved, src, total * sizeof(float));
            break;
        case WasapiSampleFmt::Pcm16: {
            const auto* s = reinterpret_cast<const int16_t*>(src);
            constexpr float kScale = 1.0f / 32768.0f;
            for (size_t i = 0; i < total; ++i) dstInterleaved[i] = static_cast<float>(s[i]) * kScale;
            break;
        }
        case WasapiSampleFmt::Pcm24Packed: {
            constexpr float kScale = 1.0f / 8388608.0f;
            for (size_t i = 0; i < total; ++i) {
                const uint8_t* p = src + i * 3;
                int32_t v = static_cast<int32_t>(p[0]) | (static_cast<int32_t>(p[1]) << 8) | (static_cast<int32_t>(p[2]) << 16);
                if (v & 0x00800000) v |= ~0x00FFFFFF;
                dstInterleaved[i] = static_cast<float>(v) * kScale;
            }
            break;
        }
        case WasapiSampleFmt::Pcm24In32:
        case WasapiSampleFmt::Pcm32: {
            // In WAVEFORMATEXTENSIBLE 24-in-32, valid bits are MSB-aligned (high 24 bits of 32-bit word)
            const auto* s = reinterpret_cast<const int32_t*>(src);
            constexpr float kScale = 1.0f / 2147483648.0f;
            for (size_t i = 0; i < total; ++i) dstInterleaved[i] = static_cast<float>(s[i]) * kScale;
            break;
        }
    }
}

void encodePlanarFloatToWasapi(const dsp::AudioBuffer& srcPlanar, BYTE* dst, UINT32 frames, ChannelCount hwCh, WasapiSampleFmt fmt) noexcept {
    switch (fmt) {
        case WasapiSampleFmt::Float32: {
            auto* out = reinterpret_cast<float*>(dst);
            for (UINT32 i = 0; i < frames; ++i) {
                for (ChannelCount c = 0; c < hwCh; ++c) {
                    const float v = (c < srcPlanar.channels()) ? srcPlanar.channelData(c)[i] : 0.0f;
                    out[static_cast<size_t>(i) * hwCh + c] = v;
                }
            }
            break;
        }
        case WasapiSampleFmt::Pcm16: {
            auto* out = reinterpret_cast<int16_t*>(dst);
            for (UINT32 i = 0; i < frames; ++i) {
                for (ChannelCount c = 0; c < hwCh; ++c) {
                    const float v = std::clamp((c < srcPlanar.channels()) ? srcPlanar.channelData(c)[i] : 0.0f, -1.0f, 1.0f);
                    out[static_cast<size_t>(i) * hwCh + c] = static_cast<int16_t>(v * 32767.0f);
                }
            }
            break;
        }
        case WasapiSampleFmt::Pcm24Packed: {
            for (UINT32 i = 0; i < frames; ++i) {
                for (ChannelCount c = 0; c < hwCh; ++c) {
                    const float v = std::clamp((c < srcPlanar.channels()) ? srcPlanar.channelData(c)[i] : 0.0f, -1.0f, 1.0f);
                    const int32_t iv = static_cast<int32_t>(static_cast<double>(v) * 8388607.0);
                    BYTE* p = dst + (static_cast<size_t>(i) * hwCh + c) * 3;
                    p[0] = static_cast<BYTE>(iv & 0xFF);
                    p[1] = static_cast<BYTE>((iv >> 8) & 0xFF);
                    p[2] = static_cast<BYTE>((iv >> 16) & 0xFF);
                }
            }
            break;
        }
        case WasapiSampleFmt::Pcm24In32:
        case WasapiSampleFmt::Pcm32: {
            auto* out = reinterpret_cast<int32_t*>(dst);
            const int32_t mask = (fmt == WasapiSampleFmt::Pcm24In32) ? ~0xFF : ~0;
            for (UINT32 i = 0; i < frames; ++i) {
                for (ChannelCount c = 0; c < hwCh; ++c) {
                    const float v = std::clamp((c < srcPlanar.channels()) ? srcPlanar.channelData(c)[i] : 0.0f, -1.0f, 1.0f);
                    out[static_cast<size_t>(i) * hwCh + c] =
                        static_cast<int32_t>(static_cast<double>(v) * 2147483647.0) & mask;
                }
            }
            break;
        }
    }
}

bool isDeviceInvalidatedHr(HRESULT hr) noexcept {
    return hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING;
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
    WasapiSampleFmt renderFmt{WasapiSampleFmt::Float32};
    WasapiSampleFmt captureFmt{WasapiSampleFmt::Float32};
    dsp::AudioBuffer inputBuf;
    dsp::AudioBuffer outputBuf;
    core::SpscRingBuffer<float> captureBridge{48000 * 8};
    std::vector<float> rtCaptureInterleaved;
    std::vector<float> captureConvertScratch;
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
            LPWSTR defaultIdW = nullptr;
            std::string defaultIdStr;
            IMMDevice* defDev = nullptr;
            if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &defDev)) && defDev) {
                if (SUCCEEDED(defDev->GetId(&defaultIdW)) && defaultIdW) {
                    defaultIdStr = wideToUtf8(defaultIdW);
                    CoTaskMemFree(defaultIdW);
                }
                defDev->Release();
            }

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
                        info.supportedSampleRates = {sr, 48000.0, 44100.0};
                        info.isDefault = (!defaultIdStr.empty() && idStr == defaultIdStr) || (defaultIdStr.empty() && i == 0);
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
    resetRequested_.store(false, std::memory_order_release);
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
    if (!impl_->renderDevice ||
        FAILED(impl_->renderDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                             reinterpret_cast<void**>(&impl_->renderClient))) ||
        !impl_->renderClient) {
        enumerator->Release();
        close();
        return false;
    }

    const uint32_t reqSr = config.sampleRate > 0.0 ? static_cast<uint32_t>(std::lround(config.sampleRate)) : 48000u;
    const BufferSize reqBuf = config.bufferSize > 0 ? config.bufferSize : kRecommendedDefaultBufferSize;
    HRESULT hr = E_FAIL;

    if (exclusiveMode_) {
        // HIGH-02: Never pass GetMixFormat() to Exclusive mode! Negotiate supported format + align buffer size.
        WAVEFORMATEXTENSIBLE exclFmt{};
        WasapiSampleFmt chosenFmt = WasapiSampleFmt::Float32;
        if (!negotiateExclusiveFormat(impl_->renderClient, reqSr,
                                      static_cast<uint16_t>(std::max<ChannelCount>(2, config.outputChannels)),
                                      exclFmt, chosenFmt)) {
            enumerator->Release();
            close();
            return false;
        }
        hr = initializeExclusiveAligned(impl_->renderDevice, impl_->renderClient, &exclFmt.Format, reqBuf);
        actualSampleRate_ = static_cast<double>(exclFmt.Format.nSamplesPerSec);
        impl_->renderHwChannels = exclFmt.Format.nChannels;
        impl_->renderFmt = chosenFmt;
    } else {
        WAVEFORMATEX* renderMixFmt = nullptr;
        if (FAILED(impl_->renderClient->GetMixFormat(&renderMixFmt)) || !renderMixFmt) {
            enumerator->Release();
            close();
            return false;
        }
        impl_->renderFmt = detectWaveFormat(renderMixFmt);
        impl_->renderHwChannels = renderMixFmt->nChannels;

        REFERENCE_TIME hnsDuration = static_cast<REFERENCE_TIME>(
            (10000000.0 * static_cast<double>(reqBuf)) / static_cast<double>(reqSr));
        if (hnsDuration < 10000) hnsDuration = 10000;

        // If requested SR differs from desktop mixer SR, use WASAPI kernel SRC (AUTOCONVERTPCM)
        if (reqSr > 0 && renderMixFmt->nSamplesPerSec != reqSr) {
            const size_t fmtBytes = sizeof(WAVEFORMATEX) + renderMixFmt->cbSize;
            std::vector<uint8_t> customCopy(fmtBytes);
            std::memcpy(customCopy.data(), renderMixFmt, fmtBytes);
            auto* customFmt = reinterpret_cast<WAVEFORMATEX*>(customCopy.data());
            customFmt->nSamplesPerSec = reqSr;
            customFmt->nAvgBytesPerSec = customFmt->nSamplesPerSec * customFmt->nBlockAlign;
            hr = impl_->renderClient->Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                hnsDuration, 0, customFmt, nullptr);
            if (SUCCEEDED(hr)) {
                actualSampleRate_ = static_cast<double>(reqSr);
            }
        }
        if (FAILED(hr)) {
            hnsDuration = static_cast<REFERENCE_TIME>(
                (10000000.0 * static_cast<double>(reqBuf)) / static_cast<double>(renderMixFmt->nSamplesPerSec));
            if (hnsDuration < 10000) hnsDuration = 10000;
            hr = impl_->renderClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                                 hnsDuration, 0, renderMixFmt, nullptr);
            actualSampleRate_ = static_cast<double>(renderMixFmt->nSamplesPerSec);
        }
        CoTaskMemFree(renderMixFmt);
    }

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

    // Optional full-duplex capture endpoint matched to `actualSampleRate_` (zero SR drift!)
    impl_->captureHwChannels = 0;
    if (config.inputChannels > 0 || !config.selectedInputChannels.empty()) {
        const std::string inId = !config.inputDeviceId.empty() ? config.inputDeviceId : config.deviceId;
        impl_->captureDevice = findEndpoint(enumerator, eCapture, inId);
        if (impl_->captureDevice &&
            SUCCEEDED(impl_->captureDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                                     reinterpret_cast<void**>(&impl_->captureClient))) &&
            impl_->captureClient) {
            const uint32_t targetCapSr = static_cast<uint32_t>(std::lround(actualSampleRate_));
            HRESULT capHr = E_FAIL;

            if (exclusiveMode_) {
                WAVEFORMATEXTENSIBLE capExcl{};
                WasapiSampleFmt capChosen = WasapiSampleFmt::Float32;
                if (negotiateExclusiveFormat(impl_->captureClient, targetCapSr,
                                             static_cast<uint16_t>(std::max<ChannelCount>(1, config.inputChannels)),
                                             capExcl, capChosen) &&
                    capExcl.Format.nSamplesPerSec == targetCapSr) {
                    capHr = initializeExclusiveAligned(impl_->captureDevice, impl_->captureClient,
                                                       &capExcl.Format, impl_->renderBufferFrames);
                    if (SUCCEEDED(capHr)) {
                        impl_->captureHwChannels = capExcl.Format.nChannels;
                        impl_->captureFmt = capChosen;
                    }
                }
            } else {
                WAVEFORMATEX* capFmt = nullptr;
                if (SUCCEEDED(impl_->captureClient->GetMixFormat(&capFmt)) && capFmt) {
                    impl_->captureFmt = detectWaveFormat(capFmt);
                    const ChannelCount capCh = capFmt->nChannels;
                    const REFERENCE_TIME capHns = static_cast<REFERENCE_TIME>(
                        (10000000.0 * static_cast<double>(impl_->renderBufferFrames)) / actualSampleRate_);

                    if (capFmt->nSamplesPerSec != targetCapSr) {
                        const size_t fmtBytes = sizeof(WAVEFORMATEX) + capFmt->cbSize;
                        std::vector<uint8_t> customCopy(fmtBytes);
                        std::memcpy(customCopy.data(), capFmt, fmtBytes);
                        auto* customCap = reinterpret_cast<WAVEFORMATEX*>(customCopy.data());
                        customCap->nSamplesPerSec = targetCapSr;
                        customCap->nAvgBytesPerSec = customCap->nSamplesPerSec * customCap->nBlockAlign;
                        capHr = impl_->captureClient->Initialize(
                            AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                            capHns, 0, customCap, nullptr);
                    } else {
                        capHr = impl_->captureClient->Initialize(
                            AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                            capHns, 0, capFmt, nullptr);
                    }
                    if (SUCCEEDED(capHr)) {
                        impl_->captureHwChannels = capCh;
                    }
                    CoTaskMemFree(capFmt);
                }
            }

            if (SUCCEEDED(capHr)) {
                impl_->captureEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                if (impl_->captureEvent &&
                    SUCCEEDED(impl_->captureClient->SetEventHandle(impl_->captureEvent)) &&
                    SUCCEEDED(impl_->captureClient->GetBufferSize(&impl_->captureBufferFrames)) &&
                    SUCCEEDED(impl_->captureClient->GetService(__uuidof(IAudioCaptureClient),
                                                               reinterpret_cast<void**>(&impl_->captureService)))) {
                    REFERENCE_TIME inLat = 0;
                    if (SUCCEEDED(impl_->captureClient->GetStreamLatency(&inLat))) {
                        impl_->driverInputSamples =
                            static_cast<uint32_t>((static_cast<double>(inLat) / 10000000.0) * actualSampleRate_);
                    }
                } else {
                    impl_->captureHwChannels = 0;
                }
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
    const uint32_t capScratchFrames = std::max<uint32_t>(actualBufferSize_ * 4u, 4096u);
    impl_->captureConvertScratch.assign(static_cast<size_t>(capScratchFrames) * inCh, 0.0f);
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
    if (impl_->captureClient && impl_->captureHwChannels > 0) {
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
                for (;;) {
                    const HRESULT phr = impl_->captureService->GetNextPacketSize(&packetFrames);
                    if (isDeviceInvalidatedHr(phr)) {
                        resetRequested_.store(true, std::memory_order_release);
                        break;
                    }
                    if (FAILED(phr) || packetFrames == 0) break;

                    BYTE* data = nullptr;
                    UINT32 numFrames = 0;
                    DWORD flags = 0;
                    const HRESULT ghr = impl_->captureService->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
                    if (isDeviceInvalidatedHr(ghr)) {
                        resetRequested_.store(true, std::memory_order_release);
                        break;
                    }
                    if (SUCCEEDED(ghr)) {
                        const size_t samples = static_cast<size_t>(numFrames) * ch;
                        if (samples <= impl_->captureConvertScratch.size()) {
                            if (data && !(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                                decodeInterleavedToFloat(data, impl_->captureConvertScratch.data(),
                                                         numFrames, ch, impl_->captureFmt);
                            } else {
                                std::memset(impl_->captureConvertScratch.data(), 0, samples * sizeof(float));
                            }
                            impl_->captureBridge.push(impl_->captureConvertScratch.data(), samples);
                        }
                        impl_->captureService->ReleaseBuffer(numFrames);
                    } else {
                        break;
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
                const HRESULT phr = impl_->renderClient->GetCurrentPadding(&padding);
                if (isDeviceInvalidatedHr(phr)) {
                    resetRequested_.store(true, std::memory_order_release);
                    break;
                }
                if (FAILED(phr)) continue;
            }
            const UINT32 framesToWrite = (impl_->renderBufferFrames > padding)
                                             ? (impl_->renderBufferFrames - padding)
                                             : 0;
            if (framesToWrite == 0 || framesToWrite > actualBufferSize_) {
                continue;
            }
            BYTE* dst = nullptr;
            const HRESULT bhr = impl_->renderService->GetBuffer(framesToWrite, &dst);
            if (isDeviceInvalidatedHr(bhr)) {
                resetRequested_.store(true, std::memory_order_release);
                break;
            }
            if (SUCCEEDED(bhr) && dst != nullptr) {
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

                encodePlanarFloatToWasapi(impl_->outputBuf, dst, framesToWrite,
                                          impl_->renderHwChannels, impl_->renderFmt);
                const HRESULT rhr = impl_->renderService->ReleaseBuffer(framesToWrite, 0);
                if (isDeviceInvalidatedHr(rhr)) {
                    resetRequested_.store(true, std::memory_order_release);
                    break;
                }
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
    if (impl_->captureService) { impl_->captureService->Release(); impl_->captureService = nullptr; }
    if (impl_->captureClient) { impl_->captureClient->Release(); impl_->captureClient = nullptr; }
    if (impl_->captureDevice) { impl_->captureDevice->Release(); impl_->captureDevice = nullptr; }
    if (impl_->captureEvent) { CloseHandle(impl_->captureEvent); impl_->captureEvent = nullptr; }

    if (impl_->renderService) { impl_->renderService->Release(); impl_->renderService = nullptr; }
    if (impl_->renderClient) { impl_->renderClient->Release(); impl_->renderClient = nullptr; }
    if (impl_->renderDevice) { impl_->renderDevice->Release(); impl_->renderDevice = nullptr; }
    if (impl_->renderEvent) { CloseHandle(impl_->renderEvent); impl_->renderEvent = nullptr; }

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
    b.sampleRate = actualSampleRate_ > 0.0 ? actualSampleRate_ : 48000.0;
    return b;
}

} // namespace atlas::audio
