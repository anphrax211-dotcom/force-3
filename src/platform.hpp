#pragma once

// What App needs from the system around it, so that the UI code itself does
// not depend on Windows. win32_platform.cpp implements this with force's
// ScreenCapture, a Direct3D 11 texture and the app's window; tools/ui_shot.cpp
// implements it with a still image and OpenGL, to render the window to a PNG.

#include "geometry.hpp"

#include <imgui.h>
#include <opencv2/core.hpp>

#include <memory>
#include <optional>

// A running screen capture.
class FrameSource {
public:
    virtual ~FrameSource() = default;

    // Waits up to the timeout given at start for a new frame. False when
    // nothing changed or the capture is recovering from lost access.
    virtual bool grab(cv::Mat& frame) = 0;
    virtual ScreenRegion region() const = 0;
    // Throws when the region is rejected; the previous region stays.
    virtual void set_region(const ScreenRegion& region) = 0;
    // The captured monitor's size in physical pixels; empty until known.
    virtual cv::Size desktop_size() const = 0;
    virtual double avg_wait_ms() const = 0;
    virtual double avg_copy_ms() const = 0;
};

class Platform {
public:
    virtual ~Platform() = default;

    // Throws when the capture cannot start.
    virtual std::unique_ptr<FrameSource> start_capture(const ScreenRegion& region,
                                                       unsigned timeout_ms) = 0;
    // The primary monitor's size in physical pixels.
    virtual cv::Size desktop_size() const = 0;
    // The app window's visible frame in desktop coordinates (the primary
    // monitor's top-left corner is (0, 0)); nothing while minimized.
    virtual std::optional<ScreenRegion> window_rect() const = 0;

    // Copies an 8-bit BGR or BGRA frame into the preview texture. False,
    // logged, on failure; there is then nothing to show until a later upload
    // succeeds.
    virtual bool upload_preview(const cv::Mat& frame) = 0;
    // The preview for ImGui::Image(); ImTextureID{} when there is none.
    virtual ImTextureID preview_texture() const = 0;
};
