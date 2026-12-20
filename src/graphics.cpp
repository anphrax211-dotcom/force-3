#include "graphics.hpp"

#include <spdlog/spdlog.h>

#include <cstdint>

bool Graphics::create(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = 2;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferDesc.RefreshRate.Numerator = 60;
    desc.BufferDesc.RefreshRate.Denominator = 1;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = hwnd;
    desc.SampleDesc.Count = 1;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL level{};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                               levels, 2, D3D11_SDK_VERSION, &desc, &swap_chain,
                                               &device, &level, &context);
    if (FAILED(hr)) {
        spdlog::warn("no hardware Direct3D 11 device (hr=0x{:08X}); using WARP",
                     static_cast<std::uint32_t>(hr));
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                                           D3D11_SDK_VERSION, &desc, &swap_chain, &device, &level,
                                           &context);
    }
    if (FAILED(hr)) {
        spdlog::critical("D3D11CreateDeviceAndSwapChain failed (hr=0x{:08X})",
                         static_cast<std::uint32_t>(hr));
        return false;
    }
    return create_target();
}

bool Graphics::create_target() {
    ComPtr<ID3D11Texture2D> back_buffer;
    if (FAILED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))) ||
        FAILED(device->CreateRenderTargetView(back_buffer.Get(), nullptr, &target))) {
        spdlog::error("creating the render target failed");
        return false;
    }
    return true;
}

void Graphics::resize(UINT width, UINT height) {
    target.Reset();
    swap_chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    create_target();
}
