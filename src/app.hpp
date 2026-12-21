#pragma once

// The app's UI and its per-frame work: capture, detection and the ImGui
// window. Portable: the capture, the preview texture and the window come
// through Platform (win32_platform.cpp in the app). main.cpp owns the window
// and runs the loop.

#include "capture_status.hpp"
#include "geometry.hpp"
#include "log_buffer.hpp"
#include "platform.hpp"
#include "session.hpp"

#include <opencv2/core.hpp>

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

    App(DetectionSession& session, LogBuffer& log, Platform& platform, float ui_scale,
        RegistryFiles files, std::string registry_error);

    // Loop steps 2 and 3: the model swap, then capture and detection. Called
    // every iteration, also while the window is minimized.
    void update();
    // Loop step 4: this frame's UI.
    void draw();

    void start_capture();
    bool capturing() const { return capture_ != nullptr; }
    void set_ui_scale(float scale) { ui_scale_ = scale; }

    // The screen and game resolutions (see Resolution). set_resolution() saves
    // them to the settings file, if one is in use.
    const Resolution& resolution() const { return resolution_; }
    void set_resolution(const Resolution& resolution);
    // Loads the settings from `path` if it exists (a file that does not load
    // is reported in the window, and the defaults stay), and saves them there
    // from now on.
    void use_settings_file(std::string path);

    // Where models run: "cpu" or "gpu" (DirectML, or CUDA in a CUDA build of
    // ONNX Runtime). Every model is built on it, in place of models.json's
    // device; changing it rebuilds the running model (see
    // DetectionSession::set_device()). "gpu" in a build with no GPU provider
    // runs on the CPU. The default is "gpu" when the build has one. With
    // `save`, the choice goes to the settings file.
    void set_device_choice(const std::string& choice, bool save = true);
    const std::string& device_choice() const { return device_choice_; }
    // The GPU device this ONNX Runtime build offers: "dml", "cuda", or empty.
    const std::string& gpu_device() const { return gpu_device_; }

    // One line for --exit-after: what ran, for a smoke test's log.
    std::string summary(double seconds, std::uint64_t iterations) const;

private:
    cv::Size desktop_size() const;
    cv::Point reference_screen() const;
    CaptureStatus status() const;
    // The region in use while capturing, else the one the next start uses.
    ScreenRegion region_in_use() const;
    Stretch stretch() const { return stretch_of(resolution_); }
    // The FOV circle's radius in screen pixels: max_distance, or when that is
    // automatic (-1) the largest circle on the screen.
    int fov_radius() const;
    // The capture region the FOV circle asks for.
    ScreenRegion fov_capture_region() const;
    // Moves the capture region to the FOV's, at most every quarter second
    // while the circle is being resized.
    void follow_fov();
    void take_preset_region(const ScreenRegion& region);

    void stop_capture();
    void apply_region(const ScreenRegion& region);
    void reload_registry();
    void copy_preset();
    void save_snapshot();
    void count_frame();

    void draw_header();
    void draw_capture_controls();
    void draw_model_controls();
    void draw_copy_popup();
    void draw_errors();
    void draw_tuning();
    void draw_classes();
    void draw_fov_controls();
    void draw_fov_map();
    void draw_resolution_controls();
    void draw_advanced();
    void draw_model_details();
    void draw_log();
    void draw_preview();
    void draw_empty_preview();

    DetectionSession& session_;
    LogBuffer& log_;
    Platform& platform_;
    float ui_scale_;
    RegistryFiles files_;
    std::string registry_error_;  // models.json or presets.json did not load
    std::string app_error_;       // capture start, region, preview and snapshot failures
    std::string notice_;          // the last copy or snapshot, shown until replaced

    std::unique_ptr<FrameSource> capture_;
    Clock::time_point capture_started_{};
    ScreenRegion region_edit_;  // the region the next start uses

    void save_settings();

    Resolution resolution_;
    std::string settings_path_;  // empty: the settings are not saved
    std::string gpu_device_;
    std::string device_choice_;   // in effect: "cpu" or "gpu"
    std::string device_setting_;  // in the settings file: empty until chosen
    int screen_edit_[2] = {0, 0};
    int game_edit_[2] = {0, 0};
    bool custom_game_ = false;  // the game size is typed in
    // Resizing the FOV: by dragging its map (the radius it started from and
    // the screen pixels dragged since) or its slider.
    bool fov_editing_ = false;
    int fov_drag_start_ = 0;
    float fov_dragged_ = 0.0f;
    Clock::time_point region_applied_at_{};
    // A region set_region() refused, and the desktop size then: not tried
    // again until one of them changes.
    std::optional<ScreenRegion> rejected_region_;
    cv::Size rejected_desktop_;

    cv::Mat frame_;    // the last delivered frame
    cv::Mat grabbed_;  // grab()'s target, swapped with frame_ on delivery
    ScreenRegion frame_region_;  // the region frame_ was captured from
    std::optional<Clock::time_point> last_frame_time_;
    FrameResult result_;

    bool custom_reference_ = false;
    int reference_xy_[2] = {0, 0};

    char preset_name_[64] = "";
    int snapshot_count_ = 0;

    int frames_in_window_ = 0;
    Clock::time_point fps_window_start_ = Clock::now();
    double delivered_fps_ = 0.0;
    std::uint64_t log_seen_ = 0;
    std::uint64_t frames_captured_ = 0;
    std::uint64_t frames_processed_ = 0;
};
