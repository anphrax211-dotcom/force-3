#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <d3d11.h>
#include <wrl/client.h>

#include <opencv2/core.hpp>

// The live preview: each captured frame copied into a Direct3D 11 texture on
// the app's own device, for ImGui::Image(). ScreenCapture has a device of its
// own; the frame is on the CPU anyway (inference reads it there), so this is
// one upload per delivered frame.
//
// Not thread-safe: use it from the UI thread.
class PreviewTexture {
public:
    PreviewTexture(ID3D11Device* device, ID3D11DeviceContext* context);

    // Copies an 8-bit BGR or BGRA frame into the texture, recreating the
    // texture when the frame size changes. Returns false, logged, on failure,
    // after which there is nothing to show until a later upload succeeds.
    bool upload(const cv::Mat& frame);

    // Null when there is nothing to show.
    ID3D11ShaderResourceView* view() const { return view_.Get(); }
    cv::Size size() const { return size_; }

private:
    template <typename T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;

    bool create(cv::Size size);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Texture2D> texture_;
    ComPtr<ID3D11ShaderResourceView> view_;
    cv::Size size_;
    cv::Mat bgra_;  // conversion buffer, reused
};
