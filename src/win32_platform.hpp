#pragma once

// Platform for the Windows app: force's ScreenCapture (DXGI Desktop
// Duplication), the preview in a Direct3D 11 texture on the app's device, and
// the app's window.

#include "platform.hpp"
#include "preview_texture.hpp"

#include <windows.h>

class Win32Platform final : public Platform {
public:
    Win32Platform(ID3D11Device* device, ID3D11DeviceContext* context, HWND hwnd);

    std::unique_ptr<FrameSource> start_capture(const ScreenRegion& region,
                                               unsigned timeout_ms) override;
    cv::Size desktop_size() const override;
    std::optional<ScreenRegion> window_rect() const override;
    bool upload_preview(const cv::Mat& frame) override;
    ImTextureID preview_texture() const override;

private:
    PreviewTexture preview_;
    HWND hwnd_;
};
