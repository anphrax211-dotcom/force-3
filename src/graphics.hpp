#pragma once

// The Direct3D 11 device and the window's swap chain (Windows only).

#include <d3d11.h>
#include <dxgi.h>
#include <windows.h>
#include <wrl/client.h>

struct Graphics {
    template <typename T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap_chain;
    ComPtr<ID3D11RenderTargetView> target;
    bool occluded = false;  // the last Present() found the window hidden

    // A hardware device, else WARP (the software rasterizer). False, with
    // the reason logged, if neither can be created.
    bool create(HWND hwnd);
    void resize(UINT width, UINT height);

private:
    bool create_target();
};
