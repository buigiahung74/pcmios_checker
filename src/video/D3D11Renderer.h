#pragma once

#include "H264Decoder.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace pcm::video {

// Owns Direct3D 11 device, swap chain, and GPU NV12->RGBA conversion shader.
class D3D11Renderer {
public:
    D3D11Renderer() = default;
    ~D3D11Renderer();

    D3D11Renderer(const D3D11Renderer&) = delete;
    D3D11Renderer& operator=(const D3D11Renderer&) = delete;

    bool Initialize(HWND hwnd, uint32_t width, uint32_t height, std::string& outError);
    void Shutdown();

    void ResizeSwapChain(uint32_t width, uint32_t height);

    // Uploads decoded NV12 planes and converts + sharpens (CAS) to RGBA texture on GPU.
    bool UpdateVideoFrame(const DecodedFrameNV12& frame, int rotationCwSteps = 0, float sharpness = 0.65f);

    void BeginBackbufferPass(const float clearColor[4], bool waitForLatency = true);
    void Present(bool vsync);

    ID3D11Device* Device() const { return device_.Get(); }
    ID3D11DeviceContext* Context() const { return context_.Get(); }
    ID3D11ShaderResourceView* VideoSRV() const { return rgbaSrv_.Get(); }
    uint32_t VideoWidth() const { return videoWidth_; }
    uint32_t VideoHeight() const { return videoHeight_; }

private:
    bool CreateRenderTarget();
    bool CreateVideoConversionResources();
    bool EnsureVideoTextures(uint32_t srcWidth, uint32_t srcHeight, uint32_t outWidth, uint32_t outHeight);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain> swapChain_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> backbufferRtv_;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> vsRot_[4];
    Microsoft::WRL::ComPtr<ID3D11PixelShader> psLimited_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> psFull_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> psCas_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> casCb_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> pointSampler_;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> yTex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ySrv_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> uvTex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> uvSrv_;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> rawRgbaTex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rawRgbaRtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rawRgbaSrv_;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> rgbaTex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rgbaRtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rgbaSrv_;

    uint32_t srcVideoWidth_ = 0;
    uint32_t srcVideoHeight_ = 0;
    uint32_t videoWidth_ = 0;
    uint32_t videoHeight_ = 0;
    UINT swapChainFlags_ = 0;
    bool allowTearing_ = false;
    HANDLE frameWaitable_ = nullptr;
};

} // namespace pcm::video
