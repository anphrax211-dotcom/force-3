#include "preview_texture.hpp"

#include <opencv2/imgproc.hpp>
#include <spdlog/spdlog.h>

#include <cstdint>
#include <cstring>

PreviewTexture::PreviewTexture(ID3D11Device* device, ID3D11DeviceContext* context)
    : device_(device), context_(context) {}

bool PreviewTexture::create(cv::Size size) {
    texture_.Reset();
    view_.Reset();
    size_ = cv::Size();

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(size.width);
    desc.Height = static_cast<UINT>(size.height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    // BGRA: the frame's channel order, so the upload is a plain copy.
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    HRESULT hr = device_->CreateTexture2D(&desc, nullptr, &texture_);
    if (FAILED(hr)) {
        spdlog::error("PreviewTexture: CreateTexture2D {}x{} failed (hr=0x{:08X})", size.width,
                      size.height, static_cast<std::uint32_t>(hr));
        texture_.Reset();
        return false;
    }
    hr = device_->CreateShaderResourceView(texture_.Get(), nullptr, &view_);
    if (FAILED(hr)) {
        spdlog::error("PreviewTexture: CreateShaderResourceView failed (hr=0x{:08X})",
                      static_cast<std::uint32_t>(hr));
        texture_.Reset();
        view_.Reset();
        return false;
    }
    size_ = size;
    return true;
}

bool PreviewTexture::upload(const cv::Mat& frame) {
    if (frame.empty() || frame.depth() != CV_8U ||
        (frame.channels() != 3 && frame.channels() != 4)) {
        spdlog::error("PreviewTexture: unsupported frame (depth {}, {} channels)", frame.depth(),
                      frame.channels());
        return false;
    }
    const cv::Mat* source = &frame;
    if (frame.channels() == 3) {
        cv::cvtColor(frame, bgra_, cv::COLOR_BGR2BGRA);  // alpha 255
        source = &bgra_;
    }

    if (!texture_ || size_ != source->size()) {
        if (!create(source->size())) {
            return false;
        }
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context_->Map(texture_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(hr)) {
        spdlog::error("PreviewTexture: Map failed (hr=0x{:08X})", static_cast<std::uint32_t>(hr));
        return false;
    }
    const std::size_t row_bytes = static_cast<std::size_t>(source->cols) * 4;
    auto* destination = static_cast<std::uint8_t*>(mapped.pData);
    for (int y = 0; y < source->rows; ++y) {
        std::memcpy(destination + static_cast<std::size_t>(y) * mapped.RowPitch, source->ptr(y),
                    row_bytes);
    }
    context_->Unmap(texture_.Get(), 0);
    return true;
}
