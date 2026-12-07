#include "atlas/video/video_compositor.hpp"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#endif

namespace atlas::video {

std::vector<SlotRect> computeLayoutSlots(LayoutTemplate tpl, AspectRatioMode aspect) {
    std::vector<SlotRect> slots;

    if (aspect == AspectRatioMode::Landscape_16_9) {
        switch (tpl) {
            case LayoutTemplate::Grid_1:
                slots.push_back({0.0f, 0.0f, 1.0f, 1.0f});
                break;
            case LayoutTemplate::Grid_2:
                slots.push_back({0.0f, 0.0f, 0.5f, 1.0f});
                slots.push_back({0.5f, 0.0f, 0.5f, 1.0f});
                break;
            case LayoutTemplate::Grid_3:
                slots.push_back({0.0f, 0.0f, 0.5f, 0.5f});
                slots.push_back({0.5f, 0.0f, 0.5f, 0.5f});
                slots.push_back({0.25f, 0.5f, 0.5f, 0.5f});
                break;
            case LayoutTemplate::Grid_4:
                slots = {{0.0f, 0.0f, 0.5f, 0.5f}, {0.5f, 0.0f, 0.5f, 0.5f},
                         {0.0f, 0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f, 0.5f}};
                break;
            case LayoutTemplate::Grid_5:
                slots = {{0.0f, 0.0f, 1.0f / 3.0f, 0.5f}, {1.0f / 3.0f, 0.0f, 1.0f / 3.0f, 0.5f},
                         {2.0f / 3.0f, 0.0f, 1.0f / 3.0f, 0.5f},
                         {0.0f, 0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f, 0.5f}};
                break;
            case LayoutTemplate::Grid_6:
                for (int r = 0; r < 2; ++r)
                    for (int c = 0; c < 3; ++c)
                        slots.push_back({c / 3.0f, r * 0.5f, 1.0f / 3.0f, 0.5f});
                break;
            case LayoutTemplate::Grid_8:
                for (int r = 0; r < 2; ++r)
                    for (int c = 0; c < 4; ++c)
                        slots.push_back({c * 0.25f, r * 0.5f, 0.25f, 0.5f});
                break;
            default:
                slots.push_back({0.0f, 0.0f, 1.0f, 1.0f});
                break;
        }
    } else {
        switch (tpl) {
            case LayoutTemplate::Grid_2:
                slots = {{0.0f, 0.0f, 1.0f, 0.5f}, {0.0f, 0.5f, 1.0f, 0.5f}};
                break;
            case LayoutTemplate::Grid_3:
                for (int r = 0; r < 3; ++r) slots.push_back({0.0f, r / 3.0f, 1.0f, 1.0f / 3.0f});
                break;
            case LayoutTemplate::Grid_4:
                for (int r = 0; r < 2; ++r)
                    for (int c = 0; c < 2; ++c)
                        slots.push_back({c * 0.5f, r * 0.5f, 0.5f, 0.5f});
                break;
            case LayoutTemplate::Grid_5:
                slots = {{0.0f, 0.0f, 0.5f, 1.0f / 3.0f}, {0.5f, 0.0f, 0.5f, 1.0f / 3.0f},
                         {0.0f, 1.0f / 3.0f, 0.5f, 1.0f / 3.0f}, {0.5f, 1.0f / 3.0f, 0.5f, 1.0f / 3.0f},
                         {0.0f, 2.0f / 3.0f, 1.0f, 1.0f / 3.0f}};
                break;
            case LayoutTemplate::Grid_6:
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 2; ++c)
                        slots.push_back({c * 0.5f, r / 3.0f, 0.5f, 1.0f / 3.0f});
                break;
            case LayoutTemplate::Grid_8:
                for (int r = 0; r < 4; ++r)
                    for (int c = 0; c < 2; ++c)
                        slots.push_back({c * 0.5f, r * 0.25f, 0.5f, 0.25f});
                break;
            default:
                slots.push_back({0.0f, 0.0f, 1.0f, 1.0f});
                break;
        }
    }

    return slots;
}

double mapAudioClockToVideoSeconds(SamplePos audioSamplePos,
                                   SampleRate audioSampleRate,
                                   const VideoClipTrack& clip) noexcept {
    if (audioSampleRate <= 0.0) return 0.0;
    const double masterSec = static_cast<double>(audioSamplePos) / audioSampleRate;
    const double localSec = masterSec - clip.timelineStartSec;
    const double driftScale = 1.0 + (clip.calibration.driftPpm * 1e-6);
    return localSec * driftScale + (clip.calibration.offsetMs * 0.001);
}

namespace {

struct PreparedSlotJob {
    const VideoFrameRGBA* src{nullptr};
    uint32_t x0{0}, y0{0}, x1{0}, y1{0};
    float invW{1.0f}, invH{1.0f};
    float cropU0{0.0f}, cropSpanU{1.0f};
    float cropV0{0.0f}, cropSpanV{1.0f};
    float posX{0.0f}, posY{0.0f}, invScale{1.0f};
    int rot{0};
    float expMul{1.0f}, contrast{1.0f}, sat{1.0f}, temp{0.0f}, bright{0.0f};
    bool identityColor{true};
    SlotRect normRect{};
};

void renderSlotRowsCpu(const PreparedSlotJob& j, uint32_t rowBegin, uint32_t rowEnd,
                       uint32_t dstW, uint8_t* dstPixels) {
    for (uint32_t y = rowBegin; y < rowEnd; ++y) {
        const float vSlot = static_cast<float>(y - j.y0) * j.invH;
        const float vScaled = (vSlot - 0.5f - j.posY) * j.invScale + 0.5f;
        if (vScaled < 0.0f || vScaled >= 1.0f) continue;

        for (uint32_t x = j.x0; x < j.x1; ++x) {
            const float uSlot = static_cast<float>(x - j.x0) * j.invW;
            const float uScaled = (uSlot - 0.5f - j.posX) * j.invScale + 0.5f;
            if (uScaled < 0.0f || uScaled >= 1.0f) continue;

            float uRot = uScaled;
            float vRot = vScaled;
            if (j.rot == 90) {
                uRot = vScaled;
                vRot = 1.0f - uScaled;
            } else if (j.rot == 180) {
                uRot = 1.0f - uScaled;
                vRot = 1.0f - vScaled;
            } else if (j.rot == 270) {
                uRot = 1.0f - vScaled;
                vRot = uScaled;
            }

            const float uSrc = std::clamp(j.cropU0 + uRot * j.cropSpanU, 0.0f, 0.9999f);
            const float vSrc = std::clamp(j.cropV0 + vRot * j.cropSpanV, 0.0f, 0.9999f);
            const uint32_t sx = static_cast<uint32_t>(uSrc * j.src->width);
            const uint32_t sy = static_cast<uint32_t>(vSrc * j.src->height);
            const size_t si = (static_cast<size_t>(sy) * j.src->width + sx) * 4;
            const size_t di = (static_cast<size_t>(y) * dstW + x) * 4;

            if (j.identityColor) {
                dstPixels[di + 0] = j.src->pixels[si + 0];
                dstPixels[di + 1] = j.src->pixels[si + 1];
                dstPixels[di + 2] = j.src->pixels[si + 2];
                dstPixels[di + 3] = 255u;
                continue;
            }

            float r = static_cast<float>(j.src->pixels[si + 0]) / 255.0f;
            float g = static_cast<float>(j.src->pixels[si + 1]) / 255.0f;
            float b = static_cast<float>(j.src->pixels[si + 2]) / 255.0f;

            r = ((r * j.expMul + j.bright) - 0.5f) * j.contrast + 0.5f;
            g = ((g * j.expMul + j.bright) - 0.5f) * j.contrast + 0.5f;
            b = ((b * j.expMul + j.bright) - 0.5f) * j.contrast + 0.5f;

            r += j.temp * 0.08f;
            b -= j.temp * 0.08f;

            const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            r = luma + (r - luma) * j.sat;
            g = luma + (g - luma) * j.sat;
            b = luma + (b - luma) * j.sat;

            dstPixels[di + 0] = static_cast<uint8_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f);
            dstPixels[di + 1] = static_cast<uint8_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f);
            dstPixels[di + 2] = static_cast<uint8_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f);
            dstPixels[di + 3] = 255u;
        }
    }
}

// Persistent non-RT worker pool for tiled CPU composition (zero thread spawns per frame).
class CompositorThreadPool {
public:
    CompositorThreadPool() {
        const uint32_t hw = std::clamp(std::thread::hardware_concurrency(), 2u, 8u);
        const uint32_t n = hw - 1;
        workers_.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            workers_.emplace_back([this, i] { workerLoop(i); });
        }
    }

    ~CompositorThreadPool() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
            ++gen_;
        }
        cv_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) t.join();
        }
    }

    void parallelFor(uint32_t numSlices, const std::function<void(uint32_t, uint32_t)>& fn) {
        if (numSlices <= 1 || workers_.empty()) {
            fn(0, 1);
            return;
        }
        const uint32_t totalThreads = std::min<uint32_t>(numSlices, static_cast<uint32_t>(workers_.size()) + 1);
        std::unique_lock<std::mutex> lk(batchMu_); // serialize callers cleanly
        {
            std::lock_guard<std::mutex> qlk(mu_);
            fn_ = &fn;
            activeThreads_ = totalThreads;
            remaining_ = totalThreads - 1;
            ++gen_;
        }
        cv_.notify_all();
        fn(0, totalThreads);
        {
            std::unique_lock<std::mutex> qlk(mu_);
            doneCv_.wait(qlk, [this] { return remaining_ == 0; });
            fn_ = nullptr;
        }
    }

    [[nodiscard]] size_t threadCount() const noexcept { return workers_.size() + 1; }

private:
    void workerLoop(uint32_t workerIdx) {
        uint64_t seen = 0;
        for (;;) {
            const std::function<void(uint32_t, uint32_t)>* localFn = nullptr;
            uint32_t total = 0;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [&] { return stop_ || gen_ != seen; });
                if (stop_) return;
                seen = gen_;
                localFn = fn_;
                total = activeThreads_;
            }
            const uint32_t sliceIdx = workerIdx + 1;
            if (localFn && sliceIdx < total) {
                (*localFn)(sliceIdx, total);
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (sliceIdx < total && remaining_ > 0 && --remaining_ == 0) {
                    doneCv_.notify_one();
                }
            }
        }
    }

    std::mutex batchMu_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::condition_variable doneCv_;
    std::vector<std::thread> workers_;
    const std::function<void(uint32_t, uint32_t)>* fn_{nullptr};
    uint64_t gen_{0};
    uint32_t activeThreads_{0};
    uint32_t remaining_{0};
    bool stop_{false};
};

CompositorThreadPool& cpuPool() {
    static CompositorThreadPool sPool;
    return sPool;
}

#ifdef _WIN32
// Real Direct3D 11 + single-pass HLSL GPU compositor (HIGH-01 / ADR-004).
class D3D11GpuCompositor {
public:
    struct alignas(16) SlotConstantBuffer {
        float slotRect[4];   // x, y, w, h (normalized)
        float cropParams[4]; // cropU0, cropSpanU, cropV0, cropSpanV
        float xformParams[4]; // posX, posY, invScale, rotCode (0,1,2,3)
        float colorParams[4]; // expMul, contrast, sat, temp
        float extraParams[4]; // bright, pad, pad, pad
    };

    D3D11GpuCompositor() { init(); }
    ~D3D11GpuCompositor() { releaseAll(); }

    [[nodiscard]] bool available() const noexcept { return ready_; }

    bool render(uint32_t dstW, uint32_t dstH, const std::vector<PreparedSlotJob>& jobs, VideoFrameRGBA& dstFrame) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!ready_) return false;
        if (!ensureRenderTarget(dstW, dstH)) return false;

        const float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        ctx_->ClearRenderTargetView(rtv_, clearColor);

        D3D11_VIEWPORT vp{};
        vp.Width = static_cast<float>(dstW);
        vp.Height = static_cast<float>(dstH);
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        ctx_->RSSetViewports(1, &vp);
        ctx_->OMSetRenderTargets(1, &rtv_, nullptr);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx_->IASetInputLayout(nullptr);
        ctx_->VSSetShader(vs_, nullptr, 0);
        ctx_->PSSetShader(ps_, nullptr, 0);
        ctx_->PSSetSamplers(0, 1, &sampler_);

        for (size_t i = 0; i < jobs.size() && i < VideoCompositor::kMaxSimultaneousTakes; ++i) {
            const auto& j = jobs[i];
            if (!ensureSlotTexture(i, j.src->width, j.src->height)) return false;
            ctx_->UpdateSubresource(slotTex_[i], 0, nullptr, j.src->pixels.data(), j.src->width * 4, 0);

            SlotConstantBuffer cb{};
            cb.slotRect[0] = j.normRect.x;
            cb.slotRect[1] = j.normRect.y;
            cb.slotRect[2] = j.normRect.width;
            cb.slotRect[3] = j.normRect.height;
            cb.cropParams[0] = j.cropU0;
            cb.cropParams[1] = j.cropSpanU;
            cb.cropParams[2] = j.cropV0;
            cb.cropParams[3] = j.cropSpanV;
            cb.xformParams[0] = j.posX;
            cb.xformParams[1] = j.posY;
            cb.xformParams[2] = j.invScale;
            cb.xformParams[3] = static_cast<float>(j.rot / 90);
            cb.colorParams[0] = j.expMul;
            cb.colorParams[1] = j.contrast;
            cb.colorParams[2] = j.sat;
            cb.colorParams[3] = j.temp;
            cb.extraParams[0] = j.bright;

            ctx_->UpdateSubresource(cbuf_, 0, nullptr, &cb, 0, 0);
            ctx_->VSSetConstantBuffers(0, 1, &cbuf_);
            ctx_->PSSetConstantBuffers(0, 1, &cbuf_);
            ctx_->PSSetShaderResources(0, 1, &slotSrv_[i]);
            ctx_->Draw(4, 0);
        }

        ID3D11ShaderResourceView* nullSrv = nullptr;
        ctx_->PSSetShaderResources(0, 1, &nullSrv);
        ctx_->CopyResource(stagingTex_, renderTex_);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx_->Map(stagingTex_, 0, D3D11_MAP_READ, 0, &mapped))) return false;
        if (dstFrame.width != dstW || dstFrame.height != dstH) dstFrame.allocate(dstW, dstH);
        const size_t rowBytes = static_cast<size_t>(dstW) * 4;
        for (uint32_t y = 0; y < dstH; ++y) {
            std::memcpy(&dstFrame.pixels[static_cast<size_t>(y) * rowBytes],
                        static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                        rowBytes);
        }
        ctx_->Unmap(stagingTex_, 0);
        return true;
    }

private:
    void init() {
        static constexpr const char* kHlsl = R"(
cbuffer SlotCB : register(b0) {
    float4 slotRect;    // x, y, w, h
    float4 cropParams;  // u0, spanU, v0, spanV
    float4 xformParams; // posX, posY, invScale, rotCode
    float4 colorParams; // expMul, contrast, sat, temp
    float4 extraParams; // bright, 0, 0, 0
};
Texture2D srcTex : register(t0);
SamplerState samp : register(s0);
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
VSOut VSMain(uint vid : SV_VertexID) {
    float2 corner = float2((vid & 1) ? 1.0 : 0.0, (vid & 2) ? 1.0 : 0.0);
    float2 canvas = slotRect.xy + corner * slotRect.zw;
    VSOut o;
    o.pos = float4(canvas.x * 2.0 - 1.0, 1.0 - canvas.y * 2.0, 0.0, 1.0);
    o.uv = corner;
    return o;
}
float4 PSMain(VSOut i) : SV_TARGET {
    float2 sc = (i.uv - 0.5 - xformParams.xy) * xformParams.z + 0.5;
    if (sc.x < 0.0 || sc.x >= 1.0 || sc.y < 0.0 || sc.y >= 1.0) return float4(0.0, 0.0, 0.0, 1.0);
    float2 ruv = sc;
    int rc = (int)(xformParams.w + 0.5);
    if (rc == 1) ruv = float2(sc.y, 1.0 - sc.x);
    else if (rc == 2) ruv = float2(1.0 - sc.x, 1.0 - sc.y);
    else if (rc == 3) ruv = float2(1.0 - sc.y, sc.x);
    float2 suv = clamp(cropParams.xy * float2(1.0, 0.0) + float2(cropParams.x + ruv.x * cropParams.y, cropParams.z + ruv.y * cropParams.w), 0.0, 0.9999);
    float3 c = srcTex.Sample(samp, suv).rgb;
    c = ((c * colorParams.x + extraParams.x) - 0.5) * colorParams.y + 0.5;
    c.r += colorParams.w * 0.08;
    c.b -= colorParams.w * 0.08;
    float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = saturate(luma + (c - luma) * colorParams.z);
    return float4(c, 1.0);
}
)";
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                     nullptr, 0, D3D11_SDK_VERSION, &dev_, &fl, &ctx_))) {
            return;
        }
        ID3DBlob* vsBlob = nullptr;
        ID3DBlob* psBlob = nullptr;
        ID3DBlob* errBlob = nullptr;
        if (FAILED(D3DCompile(kHlsl, std::strlen(kHlsl), nullptr, nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vsBlob, &errBlob))) {
            if (errBlob) errBlob->Release();
            releaseAll();
            return;
        }
        if (FAILED(D3DCompile(kHlsl, std::strlen(kHlsl), nullptr, nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psBlob, &errBlob))) {
            vsBlob->Release();
            if (errBlob) errBlob->Release();
            releaseAll();
            return;
        }
        const bool okVs = SUCCEEDED(dev_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs_));
        const bool okPs = SUCCEEDED(dev_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps_));
        vsBlob->Release();
        psBlob->Release();
        if (!okVs || !okPs) { releaseAll(); return; }

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(SlotConstantBuffer);
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(dev_->CreateBuffer(&cbd, nullptr, &cbuf_))) { releaseAll(); return; }

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(dev_->CreateSamplerState(&sd, &sampler_))) { releaseAll(); return; }

        ready_ = true;
    }

    bool ensureRenderTarget(uint32_t w, uint32_t h) {
        if (renderTex_ && rtW_ == w && rtH_ == h) return true;
        if (rtv_) { rtv_->Release(); rtv_ = nullptr; }
        if (renderTex_) { renderTex_->Release(); renderTex_ = nullptr; }
        if (stagingTex_) { stagingTex_->Release(); stagingTex_ = nullptr; }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &renderTex_))) return false;
        if (FAILED(dev_->CreateRenderTargetView(renderTex_, nullptr, &rtv_))) return false;

        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &stagingTex_))) return false;

        rtW_ = w;
        rtH_ = h;
        return true;
    }

    bool ensureSlotTexture(size_t idx, uint32_t w, uint32_t h) {
        if (slotTex_[idx] && slotW_[idx] == w && slotH_[idx] == h) return true;
        if (slotSrv_[idx]) { slotSrv_[idx]->Release(); slotSrv_[idx] = nullptr; }
        if (slotTex_[idx]) { slotTex_[idx]->Release(); slotTex_[idx] = nullptr; }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &slotTex_[idx]))) return false;
        if (FAILED(dev_->CreateShaderResourceView(slotTex_[idx], nullptr, &slotSrv_[idx]))) return false;
        slotW_[idx] = w;
        slotH_[idx] = h;
        return true;
    }

    void releaseAll() {
        for (size_t i = 0; i < VideoCompositor::kMaxSimultaneousTakes; ++i) {
            if (slotSrv_[i]) { slotSrv_[i]->Release(); slotSrv_[i] = nullptr; }
            if (slotTex_[i]) { slotTex_[i]->Release(); slotTex_[i] = nullptr; }
        }
        if (rtv_) { rtv_->Release(); rtv_ = nullptr; }
        if (renderTex_) { renderTex_->Release(); renderTex_ = nullptr; }
        if (stagingTex_) { stagingTex_->Release(); stagingTex_ = nullptr; }
        if (sampler_) { sampler_->Release(); sampler_ = nullptr; }
        if (cbuf_) { cbuf_->Release(); cbuf_ = nullptr; }
        if (vs_) { vs_->Release(); vs_ = nullptr; }
        if (ps_) { ps_->Release(); ps_ = nullptr; }
        if (ctx_) { ctx_->Release(); ctx_ = nullptr; }
        if (dev_) { dev_->Release(); dev_ = nullptr; }
        ready_ = false;
    }

    std::mutex mu_;
    bool ready_{false};
    ID3D11Device* dev_{nullptr};
    ID3D11DeviceContext* ctx_{nullptr};
    ID3D11VertexShader* vs_{nullptr};
    ID3D11PixelShader* ps_{nullptr};
    ID3D11Buffer* cbuf_{nullptr};
    ID3D11SamplerState* sampler_{nullptr};
    ID3D11Texture2D* renderTex_{nullptr};
    ID3D11Texture2D* stagingTex_{nullptr};
    ID3D11RenderTargetView* rtv_{nullptr};
    uint32_t rtW_{0}, rtH_{0};
    ID3D11Texture2D* slotTex_[VideoCompositor::kMaxSimultaneousTakes]{};
    ID3D11ShaderResourceView* slotSrv_[VideoCompositor::kMaxSimultaneousTakes]{};
    uint32_t slotW_[VideoCompositor::kMaxSimultaneousTakes]{};
    uint32_t slotH_[VideoCompositor::kMaxSimultaneousTakes]{};
};

D3D11GpuCompositor& gpuCompositor() {
    static D3D11GpuCompositor sGpu;
    return sGpu;
}
#endif

} // namespace

void VideoCompositor::setCanvas(AspectRatioMode aspect, LayoutTemplate tpl, PreviewQuality preview) {
    aspect_ = aspect;
    layout_ = tpl;
    preview_ = preview;
}

uint32_t VideoCompositor::outputWidth() const noexcept {
    const uint32_t base = (aspect_ == AspectRatioMode::Landscape_16_9) ? 1920u : 1080u;
    return std::max<uint32_t>(64u, base / static_cast<uint32_t>(preview_));
}

uint32_t VideoCompositor::outputHeight() const noexcept {
    const uint32_t base = (aspect_ == AspectRatioMode::Landscape_16_9) ? 1080u : 1920u;
    return std::max<uint32_t>(64u, base / static_cast<uint32_t>(preview_));
}

bool VideoCompositor::isGpuAccelerated() const noexcept {
#ifdef _WIN32
    return allowGpu_ && gpuCompositor().available();
#else
    return false;
#endif
}

std::string VideoCompositor::activeBackendName() const {
    if (isGpuAccelerated()) return "Direct3D 11 Hardware HLSL";
    return "Multithreaded Tiled CPU (" + std::to_string(cpuPool().threadCount()) + " threads)";
}

bool VideoCompositor::composeFrame(const std::vector<const VideoFrameRGBA*>& slotFrames,
                                   const std::vector<VideoClipTrack>& clipConfigs,
                                   VideoFrameRGBA& dstFrame) const {
    const uint32_t dstW = outputWidth();
    const uint32_t dstH = outputHeight();
    const auto slots = computeLayoutSlots(layout_, aspect_);

    std::vector<PreparedSlotJob> jobs;
    jobs.reserve(std::min(slotFrames.size(), kMaxSimultaneousTakes));

    const size_t maxInputs = std::min(slotFrames.size(), kMaxSimultaneousTakes);
    for (size_t c = 0; c < maxInputs; ++c) {
        const VideoFrameRGBA* src = slotFrames[c];
        if (!src || !src->valid()) continue;

        const bool hasCfg = (c < clipConfigs.size());
        if (hasCfg && !clipConfigs[c].visible) continue;

        const size_t targetSlot = hasCfg ? static_cast<size_t>(clipConfigs[c].slotIndex) : c;
        if (targetSlot >= slots.size()) continue;

        const SlotRect& sr = slots[targetSlot];
        const uint32_t x0 = static_cast<uint32_t>(std::clamp(sr.x, 0.0f, 1.0f) * dstW);
        const uint32_t y0 = static_cast<uint32_t>(std::clamp(sr.y, 0.0f, 1.0f) * dstH);
        const uint32_t x1 = std::min(dstW, static_cast<uint32_t>((sr.x + sr.width) * dstW));
        const uint32_t y1 = std::min(dstH, static_cast<uint32_t>((sr.y + sr.height) * dstH));
        if (x1 <= x0 || y1 <= y0) continue;

        const ColorCorrectionParams color = hasCfg ? clipConfigs[c].color : ColorCorrectionParams{};
        const ClipTransform xform = hasCfg ? clipConfigs[c].transform : ClipTransform{};

        PreparedSlotJob j;
        j.src = src;
        j.normRect = sr;
        j.x0 = x0;
        j.y0 = y0;
        j.x1 = x1;
        j.y1 = y1;
        j.invW = 1.0f / static_cast<float>(x1 - x0);
        j.invH = 1.0f / static_cast<float>(y1 - y0);

        j.cropU0 = std::clamp(xform.cropLeft, 0.0f, 0.45f);
        const float cropU1 = std::clamp(1.0f - xform.cropRight, j.cropU0 + 0.05f, 1.0f);
        j.cropSpanU = cropU1 - j.cropU0;

        j.cropV0 = std::clamp(xform.cropTop, 0.0f, 0.45f);
        const float cropV1 = std::clamp(1.0f - xform.cropBottom, j.cropV0 + 0.05f, 1.0f);
        j.cropSpanV = cropV1 - j.cropV0;

        j.posX = std::clamp(xform.posX, -1.0f, 1.0f);
        j.posY = std::clamp(xform.posY, -1.0f, 1.0f);
        const float scale = std::clamp(xform.scale, 0.1f, 8.0f);
        j.invScale = 1.0f / scale;

        int rot = ((xform.rotationDegrees % 360) + 360) % 360;
        if (rot != 90 && rot != 180 && rot != 270) rot = 0;
        j.rot = rot;

        j.expMul = std::pow(2.0f, std::clamp(color.exposure, -2.0f, 2.0f));
        j.contrast = std::clamp(color.contrast, 0.0f, 2.0f);
        j.sat = std::clamp(color.saturation, 0.0f, 2.0f);
        j.temp = std::clamp(color.temperature, -1.0f, 1.0f);
        j.bright = std::clamp(color.brightness, -0.5f, 0.5f);
        j.identityColor = (std::fabs(j.expMul - 1.0f) < 1e-4f &&
                           std::fabs(j.contrast - 1.0f) < 1e-4f &&
                           std::fabs(j.sat - 1.0f) < 1e-4f &&
                           std::fabs(j.temp) < 1e-4f &&
                           std::fabs(j.bright) < 1e-4f);
        jobs.push_back(j);
    }

#ifdef _WIN32
    if (allowGpu_ && gpuCompositor().available()) {
        if (gpuCompositor().render(dstW, dstH, jobs, dstFrame)) {
            return true;
        }
    }
#endif

    if (dstFrame.width != dstW || dstFrame.height != dstH) {
        dstFrame.allocate(dstW, dstH);
    } else {
        std::fill(dstFrame.pixels.begin(), dstFrame.pixels.end(), 0u);
    }
    // Initialize opaque alpha background across canvas
    for (size_t p = 3; p < dstFrame.pixels.size(); p += 4) {
        dstFrame.pixels[p] = 255u;
    }

    const bool useParallel = (static_cast<uint64_t>(dstW) * dstH >= 640ull * 360ull) && !jobs.empty();
    if (!useParallel) {
        for (const auto& j : jobs) {
            renderSlotRowsCpu(j, j.y0, j.y1, dstW, dstFrame.pixels.data());
        }
        return true;
    }

    auto& pool = cpuPool();
    const uint32_t slices = static_cast<uint32_t>(pool.threadCount());
    pool.parallelFor(slices, [&](uint32_t sliceIdx, uint32_t totalSlices) {
        const uint32_t band0 = (dstH * sliceIdx) / totalSlices;
        const uint32_t band1 = (dstH * (sliceIdx + 1)) / totalSlices;
        for (const auto& j : jobs) {
            const uint32_t r0 = std::max(j.y0, band0);
            const uint32_t r1 = std::min(j.y1, band1);
            if (r0 < r1) {
                renderSlotRowsCpu(j, r0, r1, dstW, dstFrame.pixels.data());
            }
        }
    });

    return true;
}

} // namespace atlas::video
