#pragma once

// The app's UI and its per-frame work (Windows only): capture, detection and
// the ImGui window. main.cpp owns the window and runs the loop.

#include "capture.hpp"
#include "capture_status.hpp"
#include "geometry.hpp"
#include "log_buffer.hpp"
#include "preview_texture.hpp"
#include "session.hpp"

#include <opencv2/core.hpp>

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

// Where the registry was loaded from, for Reload.
struct RegistryFiles {
    std::string models;
    std::string presets;
    bool presets_required = false;  // false: a missing presets file means no presets
};

class App {
public:
    using Clock = std::chrono::steady_clock;

    App(DetectionSession& session, LogBuffer& log, ID3D11Device* device,
        ID3D11DeviceContext* context, HWND hwnd, float ui_scale, RegistryFiles files,
        std::string registry_error);

    // Loop steps 2 and 3: the model swap, then capture and detection. Called
    // every iteration, also while the window is minimized.
    void update();
    // Loop step 4: this frame's UI.
    void draw();

    void start_capture();
    bool capturing() const { return capture_ != nullptr; }
    void set_ui_scale(float scale) { ui_scale_ = scale; }

    // One line for --exit-after: what ran, for a smoke test's log.
    std::string summary(double seconds, std::uint64_t iterations) const;

private:
    cv::Size desktop_size() const;
    cv::Point reference_screen() const;
    CaptureStatus status() const;
    // The region in use while capturing, else the one the next start uses.
    ScreenRegion region_in_use() const;
    // This window's visible frame on the desktop; nothing while minimized.
    std::optional<ScreenRegion> window_rect() const;

    void stop_capture();
    void apply_region(const ScreenRegion& region);
    void reload_registry();
    void copy_preset();
    void save_snapshot();
    void count_frame();

    void draw_capture_controls();
    void draw_model_controls();
    void draw_errors();
    void draw_tuning();
    void draw_classes();
    void draw_region_controls();
    void draw_status();
    void draw_log();
    void draw_preview();

    DetectionSession& session_;
    LogBuffer& log_;
    PreviewTexture preview_;
    HWND hwnd_;
    float ui_scale_;
    RegistryFiles files_;
    std::string registry_error_;  // models.json or presets.json did not load
    std::string app_error_;       // capture start, region, preview and snapshot failures
    std::string notice_;          // the last copy or snapshot, shown until replaced

    std::unique_ptr<ScreenCapture> capture_;
    Clock::time_point capture_started_{};
    ScreenRegion region_edit_;

    cv::Mat frame_;    // the last delivered frame
    cv::Mat grabbed_;  // grab()'s target, swapped with frame_ on delivery
    ScreenRegion frame_region_;  // the region frame_ was captured from
    std::optional<Clock::time_point> last_frame_time_;
    FrameResult result_;

    bool custom_reference_ = false;
    int reference_xy_[2] = {0, 0};

    char preset_name_[64] = "";
    bool preset_with_region_ = true;
    int snapshot_count_ = 0;

    int frames_in_window_ = 0;
    Clock::time_point fps_window_start_ = Clock::now();
    double delivered_fps_ = 0.0;
    std::uint64_t log_seen_ = 0;
    std::uint64_t frames_captured_ = 0;
    std::uint64_t frames_processed_ = 0;
};
