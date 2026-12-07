#include "atlas/audio/asio_backend.hpp"
#include "atlas/audio/asio_com_abi.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace atlas::audio {

#ifdef _WIN32

namespace {

struct RegisteredAsioDriver {
    std::string name;
    std::string clsidStr;
    CLSID clsid{};
};

std::vector<RegisteredAsioDriver> enumerateRegistryAsioDrivers() {
    std::vector<RegisteredAsioDriver> drivers;
    HKEY asioKey = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\ASIO", 0, KEY_READ, &asioKey) != ERROR_SUCCESS) {
        return drivers;
    }

    char subKeyName[256]{};
    DWORD idx = 0;
    while (true) {
        DWORD nameLen = sizeof(subKeyName);
        if (RegEnumKeyExA(asioKey, idx++, subKeyName, &nameLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        HKEY drvKey = nullptr;
        if (RegOpenKeyExA(asioKey, subKeyName, 0, KEY_READ, &drvKey) == ERROR_SUCCESS) {
            char clsidBuf[128]{};
            DWORD clsidSize = sizeof(clsidBuf);
            char descBuf[256]{};
            DWORD descSize = sizeof(descBuf);
            if (RegQueryValueExA(drvKey, "CLSID", nullptr, nullptr,
                                 reinterpret_cast<LPBYTE>(clsidBuf), &clsidSize) == ERROR_SUCCESS) {
                wchar_t wClsid[128]{};
                MultiByteToWideChar(CP_ACP, 0, clsidBuf, -1, wClsid, 128);
                CLSID clsid{};
                if (SUCCEEDED(CLSIDFromString(wClsid, &clsid))) {
                    RegisteredAsioDriver d;
                    d.clsid = clsid;
                    d.clsidStr = clsidBuf;
                    if (RegQueryValueExA(drvKey, "Description", nullptr, nullptr,
                                         reinterpret_cast<LPBYTE>(descBuf), &descSize) == ERROR_SUCCESS &&
                        descBuf[0] != '\0') {
                        d.name = descBuf;
                    } else {
                        d.name = subKeyName;
                    }
                    drivers.push_back(std::move(d));
                }
            }
            RegCloseKey(drvKey);
        }
    }
    RegCloseKey(asioKey);
    return drivers;
}

inline int32_t read24LE(const uint8_t* p) noexcept {
    int32_t v = static_cast<int32_t>(p[0]) |
                (static_cast<int32_t>(p[1]) << 8) |
                (static_cast<int32_t>(p[2]) << 16);
    if (v & 0x00800000) {
        v |= ~0x00FFFFFF;
    }
    return v;
}

inline void write24LE(uint8_t* p, int32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
}

inline int32_t signExtendRightAligned(int32_t v, int bits) noexcept {
    const int shift = 32 - bits;
    return (v << shift) >> shift;
}

inline int16_t bswap16(uint16_t x) noexcept {
    return static_cast<int16_t>((x >> 8) | (x << 8));
}

inline int32_t bswap32(uint32_t x) noexcept {
    return static_cast<int32_t>(((x & 0xFF000000u) >> 24) |
                                ((x & 0x00FF0000u) >> 8) |
                                ((x & 0x0000FF00u) << 8) |
                                ((x & 0x000000FFu) << 24));
}

inline int32_t read24BE(const uint8_t* p) noexcept {
    int32_t v = (static_cast<int32_t>(p[0]) << 16) |
                (static_cast<int32_t>(p[1]) << 8) |
                static_cast<int32_t>(p[2]);
    if (v & 0x00800000) v |= ~0x00FFFFFF;
    return v;
}

inline void write24BE(uint8_t* p, int32_t v) noexcept {
    p[0] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>(v & 0xFF);
}

inline void convertAsioToFloat(const void* src, float* dst, BufferSize n, ASIOSampleType type) noexcept {
    switch (type) {
        case ASIOSTInt32LSB: {
            const auto* s = static_cast<const int32_t*>(src);
            constexpr float kScale = 1.0f / 2147483648.0f;
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(s[i]) * kScale;
            break;
        }
        case ASIOSTInt32LSB24: {
            const auto* s = static_cast<const int32_t*>(src);
            constexpr float kScale = 1.0f / 8388608.0f;
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(signExtendRightAligned(s[i], 24)) * kScale;
            break;
        }
        case ASIOSTInt32LSB20: {
            const auto* s = static_cast<const int32_t*>(src);
            constexpr float kScale = 1.0f / 524288.0f;
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(signExtendRightAligned(s[i], 20)) * kScale;
            break;
        }
        case ASIOSTInt32LSB18: {
            const auto* s = static_cast<const int32_t*>(src);
            constexpr float kScale = 1.0f / 131072.0f;
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(signExtendRightAligned(s[i], 18)) * kScale;
            break;
        }
        case ASIOSTInt32LSB16: {
            const auto* s = static_cast<const int32_t*>(src);
            constexpr float kScale = 1.0f / 32768.0f;
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(signExtendRightAligned(s[i], 16)) * kScale;
            break;
        }
        case ASIOSTInt24LSB: {
            const auto* s = static_cast<const uint8_t*>(src);
            constexpr float kScale = 1.0f / 8388608.0f;
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(read24LE(s + i * 3)) * kScale;
            break;
        }
        case ASIOSTInt16LSB: {
            const auto* s = static_cast<const int16_t*>(src);
            constexpr float kScale = 1.0f / 32768.0f;
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(s[i]) * kScale;
            break;
        }
        case ASIOSTInt32MSB: {
            const auto* s = static_cast<const uint32_t*>(src);
            constexpr float kScale = 1.0f / 2147483648.0f;
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(bswap32(s[i])) * kScale;
            break;
        }
        case ASIOSTInt24MSB: {
            const auto* s = static_cast<const uint8_t*>(src);
            constexpr float kScale = 1.0f / 8388608.0f;
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(read24BE(s + i * 3)) * kScale;
            break;
        }
        case ASIOSTInt16MSB: {
            const auto* s = static_cast<const uint16_t*>(src);
            constexpr float kScale = 1.0f / 32768.0f;
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(bswap16(s[i])) * kScale;
            break;
        }
        case ASIOSTFloat32LSB: {
            std::memcpy(dst, src, n * sizeof(float));
            break;
        }
        case ASIOSTFloat32MSB: {
            const auto* s = static_cast<const uint32_t*>(src);
            for (BufferSize i = 0; i < n; ++i) {
                const uint32_t sw = static_cast<uint32_t>(bswap32(s[i]));
                float f = 0.0f;
                std::memcpy(&f, &sw, sizeof(float));
                dst[i] = f;
            }
            break;
        }
        case ASIOSTFloat64LSB: {
            const auto* s = static_cast<const double*>(src);
            for (BufferSize i = 0; i < n; ++i) dst[i] = static_cast<float>(s[i]);
            break;
        }
        default:
            std::memset(dst, 0, n * sizeof(float));
            break;
    }
}

inline void convertFloatToAsio(const float* src, void* dst, BufferSize n, ASIOSampleType type) noexcept {
    switch (type) {
        case ASIOSTInt32LSB: {
            auto* d = static_cast<int32_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                const float c = std::clamp(src[i], -1.0f, 1.0f);
                d[i] = static_cast<int32_t>(static_cast<double>(c) * 2147483647.0);
            }
            break;
        }
        case ASIOSTInt32LSB24: {
            auto* d = static_cast<int32_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                const float c = std::clamp(src[i], -1.0f, 1.0f);
                d[i] = static_cast<int32_t>(static_cast<double>(c) * 8388607.0);
            }
            break;
        }
        case ASIOSTInt32LSB20: {
            auto* d = static_cast<int32_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                const float c = std::clamp(src[i], -1.0f, 1.0f);
                d[i] = static_cast<int32_t>(static_cast<double>(c) * 524287.0);
            }
            break;
        }
        case ASIOSTInt32LSB18: {
            auto* d = static_cast<int32_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                const float c = std::clamp(src[i], -1.0f, 1.0f);
                d[i] = static_cast<int32_t>(static_cast<double>(c) * 131071.0);
            }
            break;
        }
        case ASIOSTInt32LSB16: {
            auto* d = static_cast<int32_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                const float c = std::clamp(src[i], -1.0f, 1.0f);
                d[i] = static_cast<int32_t>(c * 32767.0f);
            }
            break;
        }
        case ASIOSTInt24LSB: {
            auto* d = static_cast<uint8_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                const float c = std::clamp(src[i], -1.0f, 1.0f);
                const int32_t v = static_cast<int32_t>(static_cast<double>(c) * 8388607.0);
                write24LE(d + i * 3, v);
            }
            break;
        }
        case ASIOSTInt16LSB: {
            auto* d = static_cast<int16_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                const float c = std::clamp(src[i], -1.0f, 1.0f);
                d[i] = static_cast<int16_t>(c * 32767.0f);
            }
            break;
        }
        case ASIOSTInt32MSB: {
            auto* d = static_cast<uint32_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                const float c = std::clamp(src[i], -1.0f, 1.0f);
                const auto v = static_cast<uint32_t>(static_cast<int32_t>(static_cast<double>(c) * 2147483647.0));
                d[i] = static_cast<uint32_t>(bswap32(v));
            }
            break;
        }
        case ASIOSTInt24MSB: {
            auto* d = static_cast<uint8_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                const float c = std::clamp(src[i], -1.0f, 1.0f);
                const int32_t v = static_cast<int32_t>(static_cast<double>(c) * 8388607.0);
                write24BE(d + i * 3, v);
            }
            break;
        }
        case ASIOSTInt16MSB: {
            auto* d = static_cast<uint16_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                const float c = std::clamp(src[i], -1.0f, 1.0f);
                const auto v = static_cast<uint16_t>(static_cast<int16_t>(c * 32767.0f));
                d[i] = static_cast<uint16_t>(bswap16(v));
            }
            break;
        }
        case ASIOSTFloat32LSB: {
            std::memcpy(dst, src, n * sizeof(float));
            break;
        }
        case ASIOSTFloat32MSB: {
            auto* d = static_cast<uint32_t*>(dst);
            for (BufferSize i = 0; i < n; ++i) {
                uint32_t raw = 0;
                std::memcpy(&raw, &src[i], sizeof(float));
                d[i] = static_cast<uint32_t>(bswap32(raw));
            }
            break;
        }
        case ASIOSTFloat64LSB: {
            auto* d = static_cast<double*>(dst);
            for (BufferSize i = 0; i < n; ++i) d[i] = static_cast<double>(src[i]);
            break;
        }
        default:
            break;
    }
}

AsioBackend* g_activeAsioInstance = nullptr;

} // namespace

#endif // _WIN32

struct AsioBackend::Impl {
    AudioStreamConfig config{};
    AudioCallback callback;
    uint32_t driverInSamples{0};
    uint32_t driverOutSamples{0};
    std::string lastError;
    dsp::AudioBuffer inputBuf;
    dsp::AudioBuffer outputBuf;

#ifdef _WIN32
    IASIO* driver{nullptr};
    std::string activeClsidStr;
    AudioDeviceInfo activeDeviceInfo{};
    bool comInitialized{false};
    bool buffersCreated{false};
    bool useOutputReady{false};
    std::vector<ASIOBufferInfo> asioBuffers;
    std::vector<ASIOSampleType> inputSampleTypes;
    std::vector<ASIOSampleType> outputSampleTypes;
    size_t activeInputCount{0};
    size_t activeOutputCount{0};
    ASIOCallbacks callbacks{};

    void handleBufferSwitch(long doubleBufferIndex) noexcept {
        if (!callback || !driver) {
            return;
        }
#ifdef _WIN32
        thread_local bool mmcssRegistered = false;
        if (!mmcssRegistered) {
            DWORD taskIdx = 0;
            AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);
            mmcssRegistered = true;
        }
#endif
        const BufferSize n = config.bufferSize;

        for (size_t i = 0; i < activeInputCount; ++i) {
            void* hwBuf = asioBuffers[i].buffers[doubleBufferIndex];
            convertAsioToFloat(hwBuf, inputBuf.channelData(static_cast<ChannelCount>(i)), n, inputSampleTypes[i]);
        }

        outputBuf.clear(n);
        callback(inputBuf, outputBuf, n);

        for (size_t i = 0; i < activeOutputCount; ++i) {
            void* hwBuf = asioBuffers[activeInputCount + i].buffers[doubleBufferIndex];
            const ChannelCount srcCh = static_cast<ChannelCount>(i < outputBuf.channels() ? i : 0);
            convertFloatToAsio(outputBuf.channelData(srcCh), hwBuf, n, outputSampleTypes[i]);
        }

        if (useOutputReady) {
            driver->outputReady();
        }
    }

    static void staticBufferSwitch(long doubleBufferIndex, ASIOBool /*directProcess*/) {
        if (g_activeAsioInstance && g_activeAsioInstance->impl_) {
            g_activeAsioInstance->impl_->handleBufferSwitch(doubleBufferIndex);
        }
    }

    static ASIOTime* staticBufferSwitchTimeInfo(ASIOTime* params, long doubleBufferIndex, ASIOBool directProcess) {
        staticBufferSwitch(doubleBufferIndex, directProcess);
        return params;
    }

    static void staticSampleRateDidChange(ASIOSampleRate sRate) {
        if (g_activeAsioInstance) {
            g_activeAsioInstance->actualSampleRate_ = sRate;
            g_activeAsioInstance->resetRequested_.store(true, std::memory_order_release);
        }
    }

    static long staticAsioMessage(long selector, long value, void* /*message*/, double* /*opt*/) {
        switch (selector) {
            case kAsioSelectorSupported:
                if (value == kAsioResetRequest || value == kAsioEngineVersion ||
                    value == kAsioResyncRequest || value == kAsioLatenciesChanged ||
                    value == kAsioSupportsTimeInfo || value == kAsioBufferSizeChange) {
                    return 1;
                }
                return 0;
            case kAsioEngineVersion:
                return 2;
            case kAsioResetRequest:
            case kAsioBufferSizeChange:
                if (g_activeAsioInstance) {
                    g_activeAsioInstance->resetRequested_.store(true, std::memory_order_release);
                }
                return 1;
            case kAsioLatenciesChanged:
                if (g_activeAsioInstance && g_activeAsioInstance->impl_ && g_activeAsioInstance->impl_->driver) {
                    long inLat = 0, outLat = 0;
                    if (g_activeAsioInstance->impl_->driver->getLatencies(&inLat, &outLat) == ASE_OK) {
                        g_activeAsioInstance->impl_->driverInSamples = static_cast<uint32_t>(std::max<long>(0, inLat));
                        g_activeAsioInstance->impl_->driverOutSamples = static_cast<uint32_t>(std::max<long>(0, outLat));
                    }
                }
                return 1;
            case kAsioResyncRequest:
            case kAsioSupportsTimeInfo:
                return 1;
            default:
                return 0;
        }
    }
#endif
};

AsioBackend::AsioBackend() : impl_(std::make_unique<Impl>()) {}

AsioBackend::~AsioBackend() {
    close();
}

bool AsioBackend::isNativeAsioAvailable() noexcept {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

std::string AsioBackend::backendName() const {
#ifdef _WIN32
#if defined(ATLAS_ENABLE_ASIO)
    return "Steinberg ASIO (Native Windows — Official SDK)";
#else
    return "Steinberg ASIO (Native Windows — COM ABI)";
#endif
#else
    return "Steinberg ASIO (Windows-only; unavailable on Linux)";
#endif
}

std::vector<AudioDeviceInfo> AsioBackend::enumerateDevices() {
    std::vector<AudioDeviceInfo> result;
#ifdef _WIN32
    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninit = SUCCEEDED(hrCo);

    const auto drivers = enumerateRegistryAsioDrivers();
    for (size_t i = 0; i < drivers.size(); ++i) {
        // LOW-03: Never instantiate/init an ASIO COM driver that is already streaming in g_activeAsioInstance!
        if (g_activeAsioInstance && g_activeAsioInstance->impl_ &&
            g_activeAsioInstance->impl_->driver != nullptr &&
            g_activeAsioInstance->impl_->activeClsidStr == drivers[i].clsidStr) {
            AudioDeviceInfo cached = g_activeAsioInstance->impl_->activeDeviceInfo;
            cached.isDefault = (i == 0);
            result.push_back(std::move(cached));
            continue;
        }

        AudioDeviceInfo info;
        info.id = drivers[i].clsidStr;
        info.name = drivers[i].name;
        info.backend = BackendType::ASIO;
        info.isDefault = (i == 0);

        IASIO* drv = nullptr;
        if (SUCCEEDED(CoCreateInstance(drivers[i].clsid, nullptr, CLSCTX_INPROC_SERVER,
                                       drivers[i].clsid, reinterpret_cast<void**>(&drv))) &&
            drv != nullptr) {
            if (drv->init(GetDesktopWindow()) == ASIOTrue) {
                long inCh = 0, outCh = 0;
                if (drv->getChannels(&inCh, &outCh) == ASE_OK) {
                    info.maxInputChannels = static_cast<ChannelCount>(std::max<long>(0, inCh));
                    info.maxOutputChannels = static_cast<ChannelCount>(std::max<long>(0, outCh));

                    for (long c = 0; c < inCh; ++c) {
                        ASIOChannelInfo ci{};
                        ci.channel = c;
                        ci.isInput = ASIOTrue;
                        if (drv->getChannelInfo(&ci) == ASE_OK) {
                            info.inputChannelNames.emplace_back(ci.name);
                        }
                    }
                    for (long c = 0; c < outCh; ++c) {
                        ASIOChannelInfo ci{};
                        ci.channel = c;
                        ci.isInput = ASIOFalse;
                        if (drv->getChannelInfo(&ci) == ASE_OK) {
                            info.outputChannelNames.emplace_back(ci.name);
                        }
                    }
                }
                long minB = 0, maxB = 0, prefB = 0, gran = 0;
                if (drv->getBufferSize(&minB, &maxB, &prefB, &gran) == ASE_OK) {
                    info.minBufferSize = static_cast<BufferSize>(std::max<long>(16, minB));
                    info.maxBufferSize = static_cast<BufferSize>(std::max<long>(minB, maxB));
                    info.preferredBufferSize = static_cast<BufferSize>(std::max<long>(16, prefB));
                }
                for (double sr : {44100.0, 48000.0, 88200.0, 96000.0, 192000.0}) {
                    if (drv->canSampleRate(sr) == ASE_OK) {
                        info.supportedSampleRates.push_back(sr);
                    }
                }
            }
            drv->Release();
        }
        result.push_back(std::move(info));
    }

    if (uninit) {
        CoUninitialize();
    }
#endif
    return result;
}

bool AsioBackend::open(const AudioStreamConfig& config, AudioCallback callback) {
    close();
#ifndef _WIN32
    (void)config;
    (void)callback;
    impl_->lastError = "ASIO is only supported on Windows x64.";
    return false;
#else
    if (!callback) {
        impl_->lastError = "Audio callback is null.";
        return false;
    }

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    impl_->comInitialized = SUCCEEDED(hrCo);

    const auto drivers = enumerateRegistryAsioDrivers();
    if (drivers.empty()) {
        impl_->lastError = "No ASIO drivers found in HKLM\\SOFTWARE\\ASIO.";
        close();
        return false;
    }

    const RegisteredAsioDriver* selected = &drivers[0];
    if (!config.deviceId.empty()) {
        for (const auto& d : drivers) {
            if (d.clsidStr == config.deviceId || d.name == config.deviceId ||
                d.name.find(config.deviceId) != std::string::npos) {
                selected = &d;
                break;
            }
        }
    }

    HRESULT hr = CoCreateInstance(selected->clsid, nullptr, CLSCTX_INPROC_SERVER,
                                  selected->clsid, reinterpret_cast<void**>(&impl_->driver));
    if (FAILED(hr) || !impl_->driver) {
        impl_->lastError = "CoCreateInstance failed for ASIO driver: " + selected->name;
        close();
        return false;
    }

    void* hwnd = config.nativeWindowHandle ? config.nativeWindowHandle : static_cast<void*>(GetDesktopWindow());
    if (impl_->driver->init(hwnd) != ASIOTrue) {
        char err[128]{};
        impl_->driver->getErrorMessage(err);
        impl_->lastError = std::string("ASIO init() failed: ") + err;
        close();
        return false;
    }

    if (config.sampleRate > 0.0 && impl_->driver->canSampleRate(config.sampleRate) == ASE_OK) {
        impl_->driver->setSampleRate(config.sampleRate);
    }
    ASIOSampleRate currentSr = 48000.0;
    if (impl_->driver->getSampleRate(&currentSr) == ASE_OK && currentSr > 0.0) {
        actualSampleRate_ = currentSr;
    } else {
        actualSampleRate_ = config.sampleRate > 0.0 ? config.sampleRate : 48000.0;
    }

    long maxIn = 0, maxOut = 0;
    if (impl_->driver->getChannels(&maxIn, &maxOut) != ASE_OK) {
        impl_->lastError = "ASIO getChannels() failed.";
        close();
        return false;
    }

    long minB = 64, maxB = 2048, prefB = 256, gran = 0;
    impl_->driver->getBufferSize(&minB, &maxB, &prefB, &gran);
    long chosenBuffer = prefB;
    if (config.bufferSize > 0 &&
        config.bufferSize >= static_cast<BufferSize>(minB) &&
        config.bufferSize <= static_cast<BufferSize>(maxB)) {
        chosenBuffer = static_cast<long>(config.bufferSize);
    }
    actualBufferSize_ = static_cast<BufferSize>(chosenBuffer);

    // Cache active device descriptor for safe enumerateDevices() while active (LOW-03)
    impl_->activeClsidStr = selected->clsidStr;
    impl_->activeDeviceInfo = AudioDeviceInfo{};
    impl_->activeDeviceInfo.id = selected->clsidStr;
    impl_->activeDeviceInfo.name = selected->name;
    impl_->activeDeviceInfo.backend = BackendType::ASIO;
    impl_->activeDeviceInfo.maxInputChannels = static_cast<ChannelCount>(std::max<long>(0, maxIn));
    impl_->activeDeviceInfo.maxOutputChannels = static_cast<ChannelCount>(std::max<long>(0, maxOut));
    impl_->activeDeviceInfo.minBufferSize = static_cast<BufferSize>(std::max<long>(16, minB));
    impl_->activeDeviceInfo.maxBufferSize = static_cast<BufferSize>(std::max<long>(minB, maxB));
    impl_->activeDeviceInfo.preferredBufferSize = static_cast<BufferSize>(std::max<long>(16, prefB));
    impl_->activeDeviceInfo.supportedSampleRates = {actualSampleRate_};

    // Build independent physical input/output channel selection
    std::vector<ChannelCount> inChList = config.selectedInputChannels;
    if (inChList.empty()) {
        const ChannelCount count = std::min<ChannelCount>(config.inputChannels, static_cast<ChannelCount>(std::max<long>(0, maxIn)));
        for (ChannelCount c = 0; c < count; ++c) inChList.push_back(c);
    }
    std::vector<ChannelCount> outChList = config.selectedOutputChannels;
    if (outChList.empty()) {
        const ChannelCount count = std::min<ChannelCount>(config.outputChannels, static_cast<ChannelCount>(std::max<long>(0, maxOut)));
        for (ChannelCount c = 0; c < count; ++c) outChList.push_back(c);
    }

    impl_->asioBuffers.clear();
    impl_->inputSampleTypes.clear();
    impl_->outputSampleTypes.clear();

    for (ChannelCount ch : inChList) {
        if (static_cast<long>(ch) >= maxIn) continue;
        ASIOBufferInfo bi{};
        bi.isInput = ASIOTrue;
        bi.channelNum = static_cast<long>(ch);
        impl_->asioBuffers.push_back(bi);

        ASIOChannelInfo ci{};
        ci.channel = static_cast<long>(ch);
        ci.isInput = ASIOTrue;
        impl_->driver->getChannelInfo(&ci);
        impl_->inputSampleTypes.push_back(ci.type);
    }
    impl_->activeInputCount = impl_->inputSampleTypes.size();

    for (ChannelCount ch : outChList) {
        if (static_cast<long>(ch) >= maxOut) continue;
        ASIOBufferInfo bi{};
        bi.isInput = ASIOFalse;
        bi.channelNum = static_cast<long>(ch);
        impl_->asioBuffers.push_back(bi);

        ASIOChannelInfo ci{};
        ci.channel = static_cast<long>(ch);
        ci.isInput = ASIOFalse;
        impl_->driver->getChannelInfo(&ci);
        impl_->outputSampleTypes.push_back(ci.type);
    }
    impl_->activeOutputCount = impl_->outputSampleTypes.size();

    if (impl_->asioBuffers.empty()) {
        impl_->lastError = "No valid ASIO input or output channels selected.";
        close();
        return false;
    }

    impl_->config = config;
    impl_->config.sampleRate = actualSampleRate_;
    impl_->config.bufferSize = actualBufferSize_;
    impl_->config.inputChannels = static_cast<ChannelCount>(impl_->activeInputCount);
    impl_->config.outputChannels = static_cast<ChannelCount>(impl_->activeOutputCount);
    impl_->callback = std::move(callback);

    impl_->inputBuf.allocate(std::max<ChannelCount>(1, static_cast<ChannelCount>(impl_->activeInputCount)), actualBufferSize_);
    impl_->outputBuf.allocate(std::max<ChannelCount>(2, static_cast<ChannelCount>(impl_->activeOutputCount)), actualBufferSize_);
    impl_->inputBuf.clear(actualBufferSize_);
    impl_->outputBuf.clear(actualBufferSize_);

    impl_->callbacks.bufferSwitch = &Impl::staticBufferSwitch;
    impl_->callbacks.sampleRateDidChange = &Impl::staticSampleRateDidChange;
    impl_->callbacks.asioMessage = &Impl::staticAsioMessage;
    impl_->callbacks.bufferSwitchTimeInfo = &Impl::staticBufferSwitchTimeInfo;

    g_activeAsioInstance = this;
    resetRequested_.store(false, std::memory_order_release);

    if (impl_->driver->createBuffers(impl_->asioBuffers.data(),
                                     static_cast<long>(impl_->asioBuffers.size()),
                                     chosenBuffer,
                                     &impl_->callbacks) != ASE_OK) {
        impl_->lastError = "ASIO createBuffers() failed.";
        close();
        return false;
    }
    impl_->buffersCreated = true;

    long inLat = 0, outLat = 0;
    if (impl_->driver->getLatencies(&inLat, &outLat) == ASE_OK) {
        impl_->driverInSamples = static_cast<uint32_t>(std::max<long>(0, inLat));
        impl_->driverOutSamples = static_cast<uint32_t>(std::max<long>(0, outLat));
    }

    impl_->useOutputReady = (impl_->driver->outputReady() == ASE_OK);
    return true;
#endif
}

bool AsioBackend::start() {
#ifndef _WIN32
    return false;
#else
    if (!impl_->driver || !impl_->buffersCreated || running_.load(std::memory_order_acquire)) {
        return false;
    }
    if (impl_->driver->start() != ASE_OK) {
        impl_->lastError = "ASIO start() failed.";
        return false;
    }
    running_.store(true, std::memory_order_release);
    return true;
#endif
}

void AsioBackend::stop() {
    if (running_.exchange(false, std::memory_order_acq_rel)) {
#ifdef _WIN32
        if (impl_->driver) {
            impl_->driver->stop();
        }
#endif
    }
}

void AsioBackend::close() {
    stop();
#ifdef _WIN32
    if (impl_->driver) {
        if (impl_->buffersCreated) {
            impl_->driver->disposeBuffers();
            impl_->buffersCreated = false;
        }
        impl_->driver->Release();
        impl_->driver = nullptr;
    }
    if (g_activeAsioInstance == this) {
        g_activeAsioInstance = nullptr;
    }
    if (impl_->comInitialized) {
        CoUninitialize();
        impl_->comInitialized = false;
    }
#endif
    impl_->callback = nullptr;
}

bool AsioBackend::openControlPanel() {
#ifdef _WIN32
    if (impl_->driver) {
        return impl_->driver->controlPanel() == ASE_OK;
    }
#endif
    return false;
}

LatencyBreakdown AsioBackend::latencyBreakdown(uint32_t pluginPdcSamples) const noexcept {
    LatencyBreakdown b;
    b.driverInputSamples = impl_->driverInSamples;
    b.driverOutputSamples = impl_->driverOutSamples;
    // Note: ASIO getLatencies() already includes the driver's hardware + ASIO buffer latency;
    // engineBufferSamples is 0 unless an additional process-block (Dropout Protection) buffer is active.
    b.engineBufferSamples = 0;
    b.pluginPdcSamples = pluginPdcSamples;
    b.sampleRate = actualSampleRate_ > 0.0 ? actualSampleRate_ : impl_->config.sampleRate;
    return b;
}

std::string AsioBackend::lastError() const {
    return impl_->lastError;
}

} // namespace atlas::audio
