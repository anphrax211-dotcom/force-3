#include "win32_platform.hpp"

#include "capture.hpp"

#include <dwmapi.h>

#include <cstdint>

namespace {

CaptureRegion to_capture(const ScreenRegion& region) {
    CaptureRegion out;
    out.top = region.top;
    out.left = region.left;
    out.width = region.width;
    out.height = region.height;
    return out;
}

ScreenRegion from_capture(const CaptureRegion& region) {
    return ScreenRegion{region.top, region.left, region.width, region.height};
}

// force's ScreenCapture as a FrameSource.
class ForceCapture final : public FrameSource {
public:
    ForceCapture(const ScreenRegion& region, unsigned timeout_ms)
        : capture_(to_capture(region), timeout_ms) {}

    bool grab(cv::Mat& frame) override { return capture_.grab(frame); }
    ScreenRegion region() const override { return from_capture(capture_.get_region()); }
    void set_region(const ScreenRegion& region) override {
        capture_.set_region(to_capture(region));
    }
    cv::Size desktop_size() const override {
        return {capture_.get_desktop_width(), capture_.get_desktop_height()};
    }
    double avg_wait_ms() const override { return capture_.get_avg_wait_ms(); }
    double avg_copy_ms() const override { return capture_.get_avg_copy_ms(); }

private:
    ScreenCapture capture_;
};

}  // namespace

Win32Platform::Win32Platform(ID3D11Device* device, ID3D11DeviceContext* context, HWND hwnd)
    : preview_(device, context), hwnd_(hwnd) {}

std::unique_ptr<FrameSource> Win32Platform::start_capture(const ScreenRegion& region,
                                                          unsigned timeout_ms) {
    return std::make_unique<ForceCapture>(region, timeout_ms);
}

cv::Size Win32Platform::desktop_size() const {
    // The process is DPI aware, so these are physical pixels, as Desktop
    // Duplication's.
    return {::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN)};
}

std::optional<ScreenRegion> Win32Platform::window_rect() const {
    if (::IsIconic(hwnd_)) {
        return std::nullopt;
    }
    // The visible frame, without the invisible resize borders GetWindowRect
    // includes. Physical pixels (the process is DPI aware), in desktop
    // coordinates: the primary monitor's top-left corner is (0, 0), as for
    // capture regions.
    RECT rect{};
    if (FAILED(::DwmGetWindowAttribute(hwnd_, DWMWA_EXTENDED_FRAME_BOUNDS, &rect,
                                       sizeof(rect))) &&
        !::GetWindowRect(hwnd_, &rect)) {
        return std::nullopt;
    }
    return ScreenRegion{rect.top, rect.left, rect.right - rect.left, rect.bottom - rect.top};
}

bool Win32Platform::upload_preview(const cv::Mat& frame) { return preview_.upload(frame); }

ImTextureID Win32Platform::preview_texture() const {
    return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(preview_.view()));
}
