#include "D3D11Renderer.h"

#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace pcm::video {

namespace {

constexpr const char* kNv12ToRgbaShader = R"(
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut MakeVS(uint id, int rot) {
    VSOut o;
    float2 pos[3] = {
        float2(-1.0,  1.0),
        float2( 3.0,  1.0),
        float2(-1.0, -3.0)
    };
    float2 baseUv[3] = {
        float2(0.0, 0.0),
        float2(2.0, 0.0),
        float2(0.0, 2.0)
    };
    float2 u = baseUv[id];
    float2 r = u;
    if (rot == 1) {
        r = float2(u.y, 1.0 - u.x);
    } else if (rot == 2) {
        r = float2(1.0 - u.x, 1.0 - u.y);
    } else if (rot == 3) {
        r = float2(1.0 - u.y, u.x);
    }
    o.pos = float4(pos[id], 0.0, 1.0);
    o.uv  = r;
    return o;
}

VSOut VSMain0(uint id : SV_VertexID) { return MakeVS(id, 0); }
VSOut VSMain1(uint id : SV_VertexID) { return MakeVS(id, 1); }
VSOut VSMain2(uint id : SV_VertexID) { return MakeVS(id, 2); }
VSOut VSMain3(uint id : SV_VertexID) { return MakeVS(id, 3); }

Texture2D<float>  texY      : register(t0);
Texture2D<float2> texUV     : register(t1);
SamplerState      samp      : register(s0);
SamplerState      sampPoint : register(s1);

float4 PSMain(VSOut inp) : SV_Target {
    float y  = texY.SampleLevel(sampPoint, inp.uv, 0);
    float2 uv = texUV.Sample(samp, inp.uv) - float2(0.5, 0.5);

    // BT.709 video-range NV12 -> RGB
    float yn = 1.164383 * max(y - (16.0 / 255.0), 0.0);
    float r = yn + 1.792741 * uv.y;
    float g = yn - 0.213249 * uv.x - 0.532909 * uv.y;
    float b = yn + 2.112402 * uv.x;
    return float4(saturate(float3(r, g, b)), 1.0);
}

float4 PSMainFull(VSOut inp) : SV_Target {
    float y  = texY.SampleLevel(sampPoint, inp.uv, 0);
    float2 uv = texUV.Sample(samp, inp.uv) - float2(0.5, 0.5);

    // BT.709 full-range NV12 -> RGB
    float r = y + 1.574800 * uv.y;
    float g = y - 0.187324 * uv.x - 0.468124 * uv.y;
    float b = y + 1.855600 * uv.x;
    return float4(saturate(float3(r, g, b)), 1.0);
}

cbuffer CasParams : register(b0) {
    float2 texelSize;
    float sharpness;
    float pad;
};
Texture2D<float4> texRaw : register(t0);

float4 PSCas(VSOut inp) : SV_Target {
    float3 e = texRaw.SampleLevel(sampPoint, inp.uv, 0).rgb;
    if (sharpness <= 0.001) {
        return float4(e, 1.0);
    }
    float3 b = texRaw.SampleLevel(sampPoint, inp.uv + float2(0.0, -texelSize.y), 0).rgb;
    float3 d = texRaw.SampleLevel(sampPoint, inp.uv + float2(-texelSize.x, 0.0), 0).rgb;
    float3 f = texRaw.SampleLevel(sampPoint, inp.uv + float2(texelSize.x, 0.0), 0).rgb;
    float3 h = texRaw.SampleLevel(sampPoint, inp.uv + float2(0.0, texelSize.y), 0).rgb;

    float3 minRGB = min(e, min(min(b, d), min(f, h)));
    float3 maxRGB = max(e, max(max(b, d), max(f, h)));
    float3 amp = saturate(min(minRGB, 1.0 - maxRGB) / max(maxRGB, 1e-4));
    float3 w = -0.18 * sharpness * sqrt(amp);
    float3 rcpW = 1.0 / (1.0 + 4.0 * w);
    return float4(saturate((e + (b + d + f + h) * w) * rcpW), 1.0);
}
)";

struct CasConstants {
    float texelX;
    float texelY;
    float sharpness;
    float pad;
};

} // namespace

D3D11Renderer::~D3D11Renderer() {
    Shutdown();
}

bool D3D11Renderer::Initialize(HWND hwnd, uint32_t width, uint32_t height, std::string& outError) {
    Shutdown();

    allowTearing_ = false;
    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory5)))) {
        BOOL tearingSupport = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(
                DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearingSupport, sizeof(tearingSupport)))) {
            allowTearing_ = (tearingSupport == TRUE);
        }
    }

    swapChainFlags_ = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                      (allowTearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 3;
    sd.BufferDesc.Width = width;
    sd.BufferDesc.Height = height;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 0;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = swapChainFlags_;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    UINT flags = 0;
#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL createdLevel{};

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, _countof(levels), D3D11_SDK_VERSION,
        &sd, &swapChain_, &device_, &createdLevel, &context_);
    if (FAILED(hr) && flags != 0) {
        // Retry without D3D11 debug layer first while keeping low-latency swapchain flags.
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            levels, _countof(levels), D3D11_SDK_VERSION,
            &sd, &swapChain_, &device_, &createdLevel, &context_);
    }
    if (FAILED(hr) && swapChainFlags_ != 0) {
        swapChainFlags_ = 0;
        allowTearing_ = false;
        sd.Flags = 0;
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            levels, _countof(levels), D3D11_SDK_VERSION,
            &sd, &swapChain_, &device_, &createdLevel, &context_);
    }
    if (FAILED(hr)) {
        outError = "D3D11CreateDeviceAndSwapChain failed";
        return false;
    }

    ComPtr<IDXGIDevice1> dxgiDev;
    if (SUCCEEDED(device_.As(&dxgiDev))) {
        dxgiDev->SetMaximumFrameLatency(1);
    }
    ComPtr<IDXGISwapChain2> swapChain2;
    if (SUCCEEDED(swapChain_.As(&swapChain2))) {
        swapChain2->SetMaximumFrameLatency(1);
        if (swapChainFlags_ & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
            frameWaitable_ = swapChain2->GetFrameLatencyWaitableObject();
        }
    }

    if (!CreateRenderTarget()) {
        outError = "Failed to create D3D11 backbuffer render target";
        Shutdown();
        return false;
    }
    if (!CreateVideoConversionResources()) {
        outError = "Failed to compile NV12->RGBA D3D11 shaders";
        Shutdown();
        return false;
    }
    return true;
}

void D3D11Renderer::Shutdown() {
    rgbaSrv_.Reset();
    rgbaRtv_.Reset();
    rgbaTex_.Reset();
    rawRgbaSrv_.Reset();
    rawRgbaRtv_.Reset();
    rawRgbaTex_.Reset();
    uvSrv_.Reset();
    uvTex_.Reset();
    ySrv_.Reset();
    yTex_.Reset();
    pointSampler_.Reset();
    sampler_.Reset();
    casCb_.Reset();
    psCas_.Reset();
    psFull_.Reset();
    psLimited_.Reset();
    for (auto& vs : vsRot_) {
        vs.Reset();
    }
    backbufferRtv_.Reset();
    swapChain_.Reset();
    context_.Reset();
    device_.Reset();
    if (frameWaitable_) {
        CloseHandle(frameWaitable_);
        frameWaitable_ = nullptr;
    }
    swapChainFlags_ = 0;
    allowTearing_ = false;
    srcVideoWidth_ = 0;
    srcVideoHeight_ = 0;
    videoWidth_ = 0;
    videoHeight_ = 0;
}

bool D3D11Renderer::CreateRenderTarget() {
    ComPtr<ID3D11Texture2D> backbuffer;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backbuffer)))) return false;
    return SUCCEEDED(device_->CreateRenderTargetView(backbuffer.Get(), nullptr, &backbufferRtv_));
}

bool D3D11Renderer::CreateVideoConversionResources() {
    const char* vsEntries[4] = {"VSMain0", "VSMain1", "VSMain2", "VSMain3"};
    for (int i = 0; i < 4; ++i) {
        ComPtr<ID3DBlob> vsBlob, errBlob;
        HRESULT hr = D3DCompile(
            kNv12ToRgbaShader, std::strlen(kNv12ToRgbaShader), "nv12_to_rgba",
            nullptr, nullptr, vsEntries[i], "vs_5_0", 0, 0, &vsBlob, &errBlob);
        if (FAILED(hr)) return false;
        if (FAILED(device_->CreateVertexShader(
                vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vsRot_[i]))) {
            return false;
        }
    }

    ComPtr<ID3DBlob> psBlob, errBlob;
    HRESULT hr = D3DCompile(
        kNv12ToRgbaShader, std::strlen(kNv12ToRgbaShader), "nv12_to_rgba",
        nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psBlob, &errBlob);
    if (FAILED(hr)) return false;

    if (FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &psLimited_))) {
        return false;
    }

    ComPtr<ID3DBlob> psFullBlob;
    hr = D3DCompile(
        kNv12ToRgbaShader, std::strlen(kNv12ToRgbaShader), "nv12_to_rgba",
        nullptr, nullptr, "PSMainFull", "ps_5_0", 0, 0, &psFullBlob, &errBlob);
    if (FAILED(hr)) return false;

    if (FAILED(device_->CreatePixelShader(psFullBlob->GetBufferPointer(), psFullBlob->GetBufferSize(), nullptr, &psFull_))) {
        return false;
    }

    ComPtr<ID3DBlob> psCasBlob;
    hr = D3DCompile(
        kNv12ToRgbaShader, std::strlen(kNv12ToRgbaShader), "nv12_to_rgba",
        nullptr, nullptr, "PSCas", "ps_5_0", 0, 0, &psCasBlob, &errBlob);
    if (FAILED(hr)) return false;

    if (FAILED(device_->CreatePixelShader(psCasBlob->GetBufferPointer(), psCasBlob->GetBufferSize(), nullptr, &psCas_))) {
        return false;
    }

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(CasConstants);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&cbd, nullptr, &casCb_))) {
        return false;
    }

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(device_->CreateSamplerState(&samp, &sampler_))) return false;

    D3D11_SAMPLER_DESC ptSamp{};
    ptSamp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    ptSamp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    ptSamp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    ptSamp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    return SUCCEEDED(device_->CreateSamplerState(&ptSamp, &pointSampler_));
}

bool D3D11Renderer::EnsureVideoTextures(
    uint32_t srcWidth,
    uint32_t srcHeight,
    uint32_t outWidth,
    uint32_t outHeight) {
    if (srcWidth == 0 || srcHeight == 0 || outWidth == 0 || outHeight == 0) return false;
    if (srcWidth == srcVideoWidth_ && srcHeight == srcVideoHeight_ &&
        outWidth == videoWidth_ && outHeight == videoHeight_ && rgbaSrv_) {
        return true;
    }

    rgbaSrv_.Reset();
    rgbaRtv_.Reset();
    rgbaTex_.Reset();
    rawRgbaSrv_.Reset();
    rawRgbaRtv_.Reset();
    rawRgbaTex_.Reset();
    uvSrv_.Reset();
    uvTex_.Reset();
    ySrv_.Reset();
    yTex_.Reset();

    auto makeDynamicPlane = [&](uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                                ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11ShaderResourceView>& srv) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = fmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &tex))) return false;
        return SUCCEEDED(device_->CreateShaderResourceView(tex.Get(), nullptr, &srv));
    };

    if (!makeDynamicPlane(srcWidth, srcHeight, DXGI_FORMAT_R8_UNORM, yTex_, ySrv_)) return false;
    if (!makeDynamicPlane(srcWidth / 2, srcHeight / 2, DXGI_FORMAT_R8G8_UNORM, uvTex_, uvSrv_)) return false;

    D3D11_TEXTURE2D_DESC rd{};
    rd.Width = outWidth;
    rd.Height = outHeight;
    rd.MipLevels = 1;
    rd.ArraySize = 1;
    rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rd.SampleDesc.Count = 1;
    rd.Usage = D3D11_USAGE_DEFAULT;
    rd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&rd, nullptr, &rawRgbaTex_))) return false;
    if (FAILED(device_->CreateRenderTargetView(rawRgbaTex_.Get(), nullptr, &rawRgbaRtv_))) return false;
    if (FAILED(device_->CreateShaderResourceView(rawRgbaTex_.Get(), nullptr, &rawRgbaSrv_))) return false;

    if (FAILED(device_->CreateTexture2D(&rd, nullptr, &rgbaTex_))) return false;
    if (FAILED(device_->CreateRenderTargetView(rgbaTex_.Get(), nullptr, &rgbaRtv_))) return false;
    if (FAILED(device_->CreateShaderResourceView(rgbaTex_.Get(), nullptr, &rgbaSrv_))) return false;

    srcVideoWidth_ = srcWidth;
    srcVideoHeight_ = srcHeight;
    videoWidth_ = outWidth;
    videoHeight_ = outHeight;
    return true;
}

void D3D11Renderer::ResizeSwapChain(uint32_t width, uint32_t height) {
    if (!swapChain_ || width == 0 || height == 0) return;
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    backbufferRtv_.Reset();
    swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, swapChainFlags_);
    CreateRenderTarget();
}

bool D3D11Renderer::UpdateVideoFrame(const DecodedFrameNV12& frame, int rotationCwSteps, float sharpness) {
    if (!device_ || !context_) return false;
    if (frame.width < 2 || frame.height < 2) return false;
    const int rot = ((rotationCwSteps % 4) + 4) % 4;
    const uint32_t outW = (rot & 1) ? frame.height : frame.width;
    const uint32_t outH = (rot & 1) ? frame.width : frame.height;
    if (!EnsureVideoTextures(frame.width, frame.height, outW, outH)) return false;

    auto uploadPlane = [&](ID3D11Texture2D* tex, const uint8_t* src, uint32_t rowBytes, uint32_t rows) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context_->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
        for (uint32_t r = 0; r < rows; ++r) {
            std::memcpy(
                static_cast<uint8_t*>(mapped.pData) + static_cast<size_t>(r) * mapped.RowPitch,
                src + static_cast<size_t>(r) * rowBytes,
                rowBytes);
        }
        context_->Unmap(tex, 0);
        return true;
    };

    if (!uploadPlane(yTex_.Get(), frame.yPlane.data(), frame.width, frame.height)) return false;
    if (!uploadPlane(uvTex_.Get(), frame.uvPlane.data(), frame.width, frame.height / 2)) return false;

    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(outW);
    vp.Height = static_cast<float>(outH);
    vp.MaxDepth = 1.0f;

    ID3D11SamplerState* samps[2] = {sampler_.Get(), pointSampler_.Get()};
    ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};

    // Pass 1: Y + UV -> rotated raw RGBA texture
    {
        ID3D11RenderTargetView* rtv = rawRgbaRtv_.Get();
        ID3D11ShaderResourceView* srvs[2] = {ySrv_.Get(), uvSrv_.Get()};

        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(vsRot_[rot].Get(), nullptr, 0);
        context_->PSSetShader(frame.fullRange ? psFull_.Get() : psLimited_.Get(), nullptr, 0);
        context_->PSSetShaderResources(0, 2, srvs);
        context_->PSSetSamplers(0, 2, samps);
        context_->RSSetViewports(1, &vp);
        context_->OMSetRenderTargets(1, &rtv, nullptr);
        context_->Draw(3, 0);
        context_->PSSetShaderResources(0, 2, nullSrvs);
        context_->OMSetRenderTargets(0, nullptr, nullptr);
    }

    // Pass 2: FidelityFX-style Contrast Adaptive Sharpening (CAS) -> final RGBA texture
    {
        D3D11_MAPPED_SUBRESOURCE cbMap{};
        if (SUCCEEDED(context_->Map(casCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &cbMap))) {
            CasConstants c{};
            c.texelX = 1.0f / static_cast<float>(outW);
            c.texelY = 1.0f / static_cast<float>(outH);
            c.sharpness = (sharpness < 0.0f) ? 0.0f : ((sharpness > 1.0f) ? 1.0f : sharpness);
            c.pad = 0.0f;
            std::memcpy(cbMap.pData, &c, sizeof(c));
            context_->Unmap(casCb_.Get(), 0);
        }

        ID3D11RenderTargetView* rtv = rgbaRtv_.Get();
        ID3D11ShaderResourceView* srv0 = rawRgbaSrv_.Get();
        ID3D11Buffer* cb0 = casCb_.Get();
        ID3D11SamplerState* pt = pointSampler_.Get();

        context_->VSSetShader(vsRot_[0].Get(), nullptr, 0);
        context_->PSSetShader(psCas_.Get(), nullptr, 0);
        context_->PSSetConstantBuffers(0, 1, &cb0);
        context_->PSSetShaderResources(0, 1, &srv0);
        context_->PSSetSamplers(1, 1, &pt);
        context_->OMSetRenderTargets(1, &rtv, nullptr);
        context_->Draw(3, 0);

        context_->PSSetShaderResources(0, 1, nullSrvs);
        context_->OMSetRenderTargets(0, nullptr, nullptr);
    }
    return true;
}

void D3D11Renderer::BeginBackbufferPass(const float clearColor[4], bool waitForLatency) {
    if (waitForLatency && frameWaitable_) {
        WaitForSingleObjectEx(frameWaitable_, 10, TRUE);
    }
    ID3D11RenderTargetView* rtv = backbufferRtv_.Get();
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    context_->ClearRenderTargetView(rtv, clearColor);
}

void D3D11Renderer::Present(bool vsync) {
    if (swapChain_) {
        const UINT flags = (!vsync && allowTearing_) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
        swapChain_->Present(vsync ? 1u : 0u, flags);
    }
}

} // namespace pcm::video
