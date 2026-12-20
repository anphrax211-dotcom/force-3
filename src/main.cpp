// force-app: a live preview of force's screen capture with force-2's
// detector, in a Dear ImGui window (Win32 + Direct3D 11).
//
// One thread runs the UI, the capture and inference. ScreenCapture and
// OnnxDetector are each used from that thread only, and models are swapped
// between frames on that same thread, so the swap needs no lock.
// ModelSwitcher builds models on its own worker thread. Each loop iteration:
//   1. handles window messages (UI input),
//   2. swaps in a finished model build and applies its preset
//      (DetectionSession::poll()),
//   3. grab() -> infer() -> select_target() on a new frame,
//   4. draws the preview and the UI, and presents.
//
// The app only displays what it detects: it sends no input to, and controls
// nothing in, any other application.

#include "capture.hpp"
#include "geometry.hpp"
#include "log_buffer.hpp"
#include "preview_texture.hpp"
#include "session.hpp"

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <spdlog/spdlog.h>

#include <d3d11.h>
#include <dxgi.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

// Declared in imgui_impl_win32.h behind #if 0, so that header does not need
// <windows.h>.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam,
                                                             LPARAM lparam);

namespace {

using Clock = std::chrono::steady_clock;
template <typename T>
using ComPtr = Microsoft::WRL::ComPtr<T>;

// How long grab() waits for a new desktop frame. The loop is paced by the
// vsync'd Present(); staying under one 60 Hz frame keeps a static screen from
// halving the UI's frame rate. grab() still blocks for this long when nothing
// changed (and during force's retry backoff), so the loop does not spin, also
// while the window is minimized and Present() does not wait.
constexpr unsigned kGrabTimeoutMs = 8;
constexpr int kDefaultRegionSize = 640;
// Preview images are scaled up to at most this factor to fill the panel.
constexpr float kMaxPreviewScale = 2.0f;

const ImVec4 kErrorColor(1.0f, 0.4f, 0.4f, 1.0f);
const ImVec4 kWarningColor(1.0f, 0.75f, 0.3f, 1.0f);
const ImVec4 kGoodColor(0.5f, 0.9f, 0.5f, 1.0f);
const ImVec4 kDimColor(0.6f, 0.6f, 0.6f, 1.0f);
const ImU32 kDetectionColor = IM_COL32(0, 210, 0, 255);
const ImU32 kTargetColor = IM_COL32(255, 60, 60, 255);
const ImU32 kReferenceColor = IM_COL32(255, 220, 0, 255);

// ---- Command line ----------------------------------------------------------

struct Options {
    std::string models_path = "models.json";
    std::string presets_path = "presets.json";
    bool presets_given = false;  // the default file may be absent
    std::string model_id;     // selected at startup
    std::string preset_name;  // selected at startup
    bool start_capture = false;  // start capturing at startup
    double exit_after_s = 0.0;   // > 0: exit after this long (smoke tests)
};

enum class ParseResult { run, help, error };

void print_usage(const char* program) {
    std::printf(
        "Usage: %s [options]\n"
        "\n"
        "  --models <file>    model registry (default models.json)\n"
        "  --presets <file>   presets (default presets.json, if it exists)\n"
        "  --model <id>       load this model at startup\n"
        "  --preset <name>    apply this preset (and load its model) at startup\n"
        "  --capture          start capturing at startup\n"
        "  --exit-after <s>   exit after this many seconds, printing a summary line\n",
        program);
}

ParseResult parse_args(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            return ParseResult::help;
        }
        if (arg == "--capture") {
            options.start_capture = true;
            continue;
        }
        if (arg != "--models" && arg != "--presets" && arg != "--model" && arg != "--preset" &&
            arg != "--exit-after") {
            std::fprintf(stderr, "error: unknown option %s\n", arg.c_str());
            return ParseResult::error;
        }
        if (i + 1 >= argc) {
            std::fprintf(stderr, "error: %s needs a value\n", arg.c_str());
            return ParseResult::error;
        }
        const std::string value = argv[++i];
        if (arg == "--models") {
            options.models_path = value;
        } else if (arg == "--presets") {
            options.presets_path = value;
            options.presets_given = true;
        } else if (arg == "--model") {
            options.model_id = value;
        } else if (arg == "--preset") {
            options.preset_name = value;
        } else {  // --exit-after
            char* end = nullptr;
            const double seconds = std::strtod(value.c_str(), &end);
            if (end == value.c_str() || *end != '\0' || !(seconds > 0.0)) {
                std::fprintf(stderr, "error: --exit-after needs a number of seconds above 0\n");
                return ParseResult::error;
            }
            options.exit_after_s = seconds;
        }
    }
    if (!options.model_id.empty() && !options.preset_name.empty()) {
        std::fprintf(stderr, "error: give --model or --preset, not both\n");
        return ParseResult::error;
    }
    return ParseResult::run;
}

// ---- Direct3D 11 -----------------------------------------------------------

struct Graphics {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap_chain;
    ComPtr<ID3D11RenderTargetView> target;
    bool occluded = false;

    bool create(HWND hwnd) {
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
        HRESULT hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &desc,
            &swap_chain, &device, &level, &context);
        if (hr == DXGI_ERROR_UNSUPPORTED) {
            // No hardware device: WARP, the software rasterizer.
            hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels,
                                               2, D3D11_SDK_VERSION, &desc, &swap_chain, &device,
                                               &level, &context);
        }
        if (FAILED(hr)) {
            spdlog::critical("D3D11CreateDeviceAndSwapChain failed (hr=0x{:08X})",
                             static_cast<std::uint32_t>(hr));
            return false;
        }
        return create_target();
    }

    bool create_target() {
        ComPtr<ID3D11Texture2D> back_buffer;
        if (FAILED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))) ||
            FAILED(device->CreateRenderTargetView(back_buffer.Get(), nullptr, &target))) {
            spdlog::error("creating the render target failed");
            return false;
        }
        return true;
    }

    void resize(UINT width, UINT height) {
        target.Reset();
        swap_chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        create_target();
    }
};

// Set by the window procedure, applied by the loop.
UINT g_resize_width = 0;
UINT g_resize_height = 0;

LRESULT WINAPI window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) {
        return true;
    }
    switch (msg) {
        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED) {
                g_resize_width = LOWORD(lparam);
                g_resize_height = HIWORD(lparam);
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((wparam & 0xfff0) == SC_KEYMENU) {  // no ALT menu
                return 0;
            }
            break;
        case WM_DESTROY:
            ::PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

// ---- Small helpers ---------------------------------------------------------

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

std::string region_text(const ScreenRegion& region) {
    return std::to_string(region.width) + "x" + std::to_string(region.height) + " at (" +
           std::to_string(region.left) + ", " + std::to_string(region.top) + ")";
}

double seconds_since(Clock::time_point time) {
    return std::chrono::duration<double>(Clock::now() - time).count();
}

// One "label: value" row of a two-column table.
void table_row(const char* label, const std::string& value) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextColored(kDimColor, "%s", label);
    ImGui::TableNextColumn();
    ImGui::TextWrapped("%s", value.c_str());
}

// ---- The app ---------------------------------------------------------------

class App {
public:
    App(DetectionSession& session, LogBuffer& log, Graphics& graphics, float ui_scale,
        std::string registry_error)
        : session_(session),
          log_(log),
          preview_(graphics.device.Get(), graphics.context.Get()),
          ui_scale_(ui_scale),
          registry_error_(std::move(registry_error)) {
        const cv::Size desktop = desktop_size();
        region_edit_ = centered_region(cv::Point(desktop.width / 2, desktop.height / 2),
                                       cv::Size(kDefaultRegionSize, kDefaultRegionSize), desktop);
        reference_xy_[0] = desktop.width / 2;
        reference_xy_[1] = desktop.height / 2;
    }

    // Loop steps 2 and 3. Called every iteration, also while the window is
    // minimized.
    void update() {
        // 2. Frame boundary: no infer() is running, so a finished build can
        // be swapped in here. Its preset may bring a capture region.
        session_.poll();
        if (std::optional<ScreenRegion> region = session_.take_region_request()) {
            apply_region(*region);
        }

        // 3. Capture and detect.
        bool new_frame = false;
        if (capture_ && capture_->grab(grabbed_)) {
            std::swap(frame_, grabbed_);
            ++frames_captured_;
            frame_region_ = from_capture(capture_->get_region());
            last_frame_time_ = Clock::now();
            count_frame();
            new_frame = true;
            if (!preview_.upload(frame_)) {
                app_error_ = "the preview texture could not be updated (see the log)";
            }
        }
        if (frame_.empty()) {
            return;
        }
        // The point targets are measured from, in the frame's coordinates:
        // the frame's pixel (0, 0) is the region's top-left corner.
        const cv::Point reference = screen_to_frame(reference_screen(), frame_region_);
        // A static screen delivers no frame, but the result must still follow
        // a model swap, a preset or a slider: run the held frame again then.
        if (new_frame || !session_.is_current(result_) || reference != result_.reference) {
            result_ = session_.process(frame_, reference);
            ++frames_processed_;
        }
    }

    // Loop step 4: builds this frame's UI.
    void draw() {
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::Begin("force-app", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);

        ImGui::BeginChild("controls", ImVec2(430.0f * ui_scale_, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
        draw_capture_controls();
        draw_model_controls();
        draw_errors();
        draw_tuning();
        draw_region_controls();
        draw_status();
        draw_log();
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::BeginChild("preview", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
        draw_preview();
        ImGui::EndChild();

        ImGui::End();
    }

    bool capturing() const { return capture_ != nullptr; }
    void start() { start_capture(); }

    // One line for --exit-after: what ran, for a smoke test's log.
    std::string summary(double seconds, std::uint64_t iterations) const {
        const ActiveModel* active = session_.active();
        char text[256];
        std::snprintf(text, sizeof(text),
                      "force-app ran %.1f s: %llu loop iterations, %llu frames captured, %llu "
                      "processed; model %s; preset %s; capture %s",
                      seconds, static_cast<unsigned long long>(iterations),
                      static_cast<unsigned long long>(frames_captured_),
                      static_cast<unsigned long long>(frames_processed_),
                      active ? ("'" + active->entry.id + "'").c_str() : "none",
                      session_.preset() ? session_.preset()->name.c_str() : "none",
                      capture_ ? (last_frame_time_ ? "delivered frames" : "running, no frame")
                               : "stopped");
        std::string line = text;
        for (const std::string* error : {&registry_error_, &app_error_, &session_.last_error()}) {
            if (!error->empty()) {
                line += "; error: " + *error;
            }
        }
        return line;
    }

private:
    cv::Size desktop_size() const {
        if (capture_ && capture_->get_desktop_width() > 0) {
            return {capture_->get_desktop_width(), capture_->get_desktop_height()};
        }
        // The process is DPI aware, so these are physical pixels, as
        // Desktop Duplication's.
        return {::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN)};
    }

    // The screen point targets are measured from: the primary monitor's
    // center, or a point given in the UI.
    cv::Point reference_screen() const {
        if (custom_reference_) {
            return {reference_xy_[0], reference_xy_[1]};
        }
        const cv::Size desktop = desktop_size();
        return {desktop.width / 2, desktop.height / 2};
    }

    void start_capture() {
        try {
            capture_ = std::make_unique<ScreenCapture>(to_capture(region_edit_), kGrabTimeoutMs);
            capture_started_ = Clock::now();
            last_frame_time_.reset();
            app_error_.clear();
        } catch (const std::exception& e) {
            app_error_ = std::string("cannot start the capture: ") + e.what();
            spdlog::error("{}", app_error_);
        }
    }

    void stop_capture() {
        capture_.reset();
        delivered_fps_ = 0.0;
    }

    // Through ScreenCapture::set_region() while capturing; otherwise kept
    // for the next start.
    void apply_region(const ScreenRegion& region) {
        region_edit_ = region;
        if (!capture_) {
            return;
        }
        try {
            capture_->set_region(to_capture(region));
            app_error_.clear();
        } catch (const std::exception& e) {
            app_error_ = std::string("region ") + region_text(region) + " rejected: " + e.what();
            spdlog::error("{}", app_error_);
            region_edit_ = from_capture(capture_->get_region());
        }
    }

    void count_frame() {
        const Clock::time_point now = Clock::now();
        ++frames_in_window_;
        const double elapsed = std::chrono::duration<double>(now - fps_window_start_).count();
        if (elapsed >= 1.0) {
            delivered_fps_ = frames_in_window_ / elapsed;
            frames_in_window_ = 0;
            fps_window_start_ = now;
        }
    }

    // ---- UI sections ----

    void draw_capture_controls() {
        if (!capture_) {
            if (ImGui::Button("Start capture", ImVec2(-FLT_MIN, 0.0f))) {
                start_capture();
            }
        } else if (ImGui::Button("Stop capture", ImVec2(-FLT_MIN, 0.0f))) {
            stop_capture();
        }
        draw_capture_state();
        ImGui::Separator();
    }

    // force reports lost access (resolution changes, UAC, full-screen
    // applications) through its log and recovers by itself; the log buffer
    // keeps the last such report.
    void draw_capture_state() {
        if (!capture_) {
            ImGui::TextColored(kDimColor, "Capture stopped");
            return;
        }
        const std::optional<LogBuffer::CaptureIssue> issue = log_.capture_issue();
        const bool interrupted =
            issue && !issue->recovered && issue->when > capture_started_ &&
            (!last_frame_time_ || issue->when > *last_frame_time_);
        if (interrupted) {
            ImGui::TextColored(kWarningColor, "Capture interrupted %.0f s ago; force is retrying:",
                               seconds_since(issue->when));
            ImGui::PushStyleColor(ImGuiCol_Text, kWarningColor);
            ImGui::TextWrapped("%s", issue->text.c_str());
            ImGui::PopStyleColor();
        } else if (!last_frame_time_) {
            ImGui::Text("Capture starting...");
        } else if (seconds_since(*last_frame_time_) > 1.0) {
            ImGui::TextColored(kGoodColor, "Capturing; nothing changed in the region for %.0f s",
                               seconds_since(*last_frame_time_));
        } else {
            ImGui::TextColored(kGoodColor, "Capturing: %.0f frames/s, wait %.1f ms, copy %.1f ms",
                               delivered_fps_, capture_->get_avg_wait_ms(),
                               capture_->get_avg_copy_ms());
        }
    }

    void draw_model_controls() {
        const ActiveModel* active = session_.active();
        const std::string model_preview =
            active ? (active->entry.name == active->entry.id
                          ? active->entry.id
                          : active->entry.name + " (" + active->entry.id + ")")
                   : std::string("(none)");
        if (ImGui::BeginCombo("Model", model_preview.c_str())) {
            for (const ModelEntry& model : session_.models()) {
                const bool selected = active && active->entry.id == model.id;
                const std::string label =
                    (model.name == model.id ? model.id : model.name + " (" + model.id + ")") +
                    "##model:" + model.id;
                if (ImGui::Selectable(label.c_str(), selected)) {
                    session_.select_model(model.id);
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }

        const std::optional<Preset>& current = session_.preset();
        const std::string preset_preview = current ? current->name : std::string("(none)");
        if (ImGui::BeginCombo("Preset", preset_preview.c_str())) {
            for (const Preset& preset : session_.presets()) {
                const bool selected = current && current->name == preset.name;
                const std::string label =
                    preset.name + "  [" + preset.model_id + "]##preset:" + preset.name;
                if (ImGui::Selectable(label.c_str(), selected)) {
                    session_.select_preset(preset.name);
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }

        if (const std::optional<DetectionSession::Pending>& pending = session_.pending()) {
            ImGui::TextColored(kWarningColor, "Building %s (%.1f s); %s keeps running",
                               pending->what.c_str(), seconds_since(pending->since),
                               active ? ("'" + active->entry.id + "'").c_str() : "nothing");
        }
        ImGui::Separator();
    }

    void draw_errors() {
        const auto error_line = [](const char* id, const std::string& text) {
            ImGui::PushID(id);
            ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
            ImGui::TextWrapped("%s", text.c_str());
            ImGui::PopStyleColor();
            const bool dismiss = ImGui::SmallButton("Dismiss");
            ImGui::PopID();
            return dismiss;
        };
        if (!registry_error_.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
            ImGui::TextWrapped("%s", registry_error_.c_str());
            ImGui::PopStyleColor();
        }
        // A failed build: the current model keeps running.
        if (!session_.last_error().empty() && error_line("session", session_.last_error())) {
            session_.clear_error();
        }
        if (!app_error_.empty() && error_line("app", app_error_)) {
            app_error_.clear();
        }
    }

    void draw_tuning() {
        if (!ImGui::CollapsingHeader("Detection", ImGuiTreeNodeFlags_DefaultOpen)) {
            return;
        }
        Tuning& tuning = session_.tuning();
        ImGui::SliderFloat("conf", &tuning.conf, 0.0f, 1.0f, "%.2f",
                           ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("iou", &tuning.iou, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        const cv::Size desktop = desktop_size();
        ImGui::SliderInt("max distance", &tuning.max_distance, -1,
                         std::max(desktop.width, desktop.height),
                         tuning.max_distance < 0 ? "auto" : "%d px",
                         ImGuiSliderFlags_AlwaysClamp);
        ImGui::TextColored(kDimColor, "max distance -1 (auto): half the shorter side of the frame");
    }

    void draw_region_controls() {
        if (!ImGui::CollapsingHeader("Capture region", ImGuiTreeNodeFlags_DefaultOpen)) {
            return;
        }
        const cv::Size desktop = desktop_size();
        ImGui::TextColored(kDimColor, "Primary monitor: %dx%d", desktop.width, desktop.height);
        ImGui::InputInt("left", &region_edit_.left);
        ImGui::InputInt("top", &region_edit_.top);
        ImGui::InputInt("width", &region_edit_.width);
        ImGui::InputInt("height", &region_edit_.height);
        region_edit_.left = std::max(0, region_edit_.left);
        region_edit_.top = std::max(0, region_edit_.top);
        region_edit_.width = std::max(1, region_edit_.width);
        region_edit_.height = std::max(1, region_edit_.height);

        if (ImGui::Button(capture_ ? "Apply region" : "Set region")) {
            apply_region(region_edit_);
        }
        ImGui::SameLine();
        if (ImGui::Button("Center on reference point")) {
            apply_region(centered_region(reference_screen(),
                                         cv::Size(region_edit_.width, region_edit_.height),
                                         desktop));
        }
        if (capture_) {
            const ScreenRegion active = from_capture(capture_->get_region());
            ImGui::TextColored(active == region_edit_ ? kDimColor : kWarningColor,
                               "Capturing %s%s", region_text(active).c_str(),
                               active == region_edit_ ? "" : " (edits not applied)");
        }

        ImGui::Spacing();
        ImGui::Checkbox("Custom reference point", &custom_reference_);
        if (custom_reference_) {
            ImGui::InputInt2("x, y (screen px)", reference_xy_);
        }
        const cv::Point reference = reference_screen();
        ImGui::TextColored(kDimColor, "Targets are measured from screen (%d, %d)%s", reference.x,
                           reference.y, custom_reference_ ? "" : ", the monitor's center");
        if (!frame_.empty()) {
            const cv::Point in_frame = screen_to_frame(reference, frame_region_);
            if (!cv::Rect(0, 0, frame_.cols, frame_.rows).contains(in_frame)) {
                ImGui::TextColored(kWarningColor,
                                   "The reference point is outside the captured region");
            }
        }
    }

    // The active-model fields of the agreed log line.
    void draw_status() {
        if (!ImGui::CollapsingHeader("Active model", ImGuiTreeNodeFlags_DefaultOpen)) {
            return;
        }
        const std::optional<ActiveFields> fields = session_.active_fields();
        if (!fields) {
            ImGui::TextColored(kDimColor, "No model loaded: pick a model or a preset.");
            return;
        }
        if (ImGui::BeginTable("active", 2, ImGuiTableFlags_SizingFixedFit)) {
            table_row("id", fields->id + " (\"" + fields->name + "\")");
            table_row("path", fields->path);
            table_row("input size", fields->input);
            table_row("provider", fields->provider);
            table_row("classes",
                      std::to_string(fields->class_count) + ", names " + fields->names_source);
            table_row("preset", fields->preset);
            table_row("targets", fields->targets);
            table_row("thresholds", fields->thresholds);
            char build[32];
            std::snprintf(build, sizeof(build), "%.1f ms", fields->build_ms);
            table_row("built in", build);
            char infer[48];
            std::snprintf(infer, sizeof(infer), "%.1f ms (last 60 frames)",
                          session_.active()->detector->get_avg_inference_ms());
            table_row("inference", infer);
            ImGui::EndTable();
        }
    }

    void draw_log() {
        if (!ImGui::CollapsingHeader("Log", ImGuiTreeNodeFlags_DefaultOpen)) {
            return;
        }
        ImGui::BeginChild("log", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar);
        const bool at_bottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY();
        for (const LogBuffer::Entry& entry : log_.entries()) {
            const ImVec4 color = entry.level >= spdlog::level::err    ? kErrorColor
                                 : entry.level == spdlog::level::warn ? kWarningColor
                                                                      : kDimColor;
            ImGui::TextColored(color, "%s %s", entry.time.c_str(), entry.text.c_str());
        }
        const std::uint64_t received = log_.received();
        if (received != log_seen_ && at_bottom) {
            ImGui::SetScrollHereY(1.0f);
        }
        log_seen_ = received;
        ImGui::EndChild();
    }

    void draw_preview() {
        if (frame_.empty() || preview_.view() == nullptr) {
            ImGui::TextColored(kDimColor, capture_ ? "Waiting for the first frame..."
                                                   : "Start the capture to see the preview.");
            return;
        }

        // One line above the image: what this frame's result says.
        const ScreenRegion& region = frame_region_;
        std::string line = std::to_string(frame_.cols) + "x" + std::to_string(frame_.rows) +
                           " at (" + std::to_string(region.left) + ", " +
                           std::to_string(region.top) + ")";
        if (!result_.ran) {
            line += session_.active() ? " | not run" : " | no model";
        } else {
            char text[160];
            std::snprintf(text, sizeof(text), " | inference %.1f ms | %zu detections",
                          result_.inference_ms, result_.detections.size());
            line += text;
            if (result_.target) {
                const cv::Point screen = frame_to_screen(result_.target->center, region);
                std::snprintf(text, sizeof(text), " | target (%d, %d), screen (%d, %d)",
                              result_.target->center.x, result_.target->center.y, screen.x,
                              screen.y);
                line += text;
            } else {
                line += " | no target";
            }
        }
        if (!capture_) {
            line += " | stopped";
        }
        ImGui::TextUnformatted(line.c_str());

        const ImVec2 available = ImGui::GetContentRegionAvail();
        const PreviewLayout layout = fit_preview(
            frame_.size(), cv::Size2f(available.x, available.y), kMaxPreviewScale);
        if (layout.scale <= 0.0f) {
            return;
        }
        const ImVec2 cursor = ImGui::GetCursorScreenPos();
        const ImVec2 top_left(cursor.x + layout.origin.x, cursor.y + layout.origin.y);
        const ImVec2 bottom_right(top_left.x + layout.size.width,
                                  top_left.y + layout.size.height);
        ImGui::SetCursorScreenPos(top_left);
        ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(preview_.view())),
                     ImVec2(layout.size.width, layout.size.height));

        // Overlays, in frame coordinates scaled onto the image.
        const auto map = [&](cv::Point2f point) {
            return ImVec2(top_left.x + point.x * layout.scale, top_left.y + point.y * layout.scale);
        };
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(top_left, bottom_right, true);

        const ImVec2 reference = map(cv::Point2f(result_.reference));
        draw->AddCircle(reference, static_cast<float>(result_.max_distance) * layout.scale,
                        kReferenceColor, 0, 1.5f);
        const float arm = 8.0f * ui_scale_;
        draw->AddLine(ImVec2(reference.x - arm, reference.y),
                      ImVec2(reference.x + arm, reference.y), kReferenceColor, 1.5f);
        draw->AddLine(ImVec2(reference.x, reference.y - arm),
                      ImVec2(reference.x, reference.y + arm), kReferenceColor, 1.5f);

        // Names from the model that produced the result: after a swap the
        // held frame is processed again before it is drawn, so they match.
        const ActiveModel* active = session_.active();
        const std::vector<std::string>* names =
            active && result_.model_generation == session_.model_generation()
                ? &active->detector->class_names()
                : nullptr;
        for (const Detection& detection : result_.detections) {
            const cv::Rect& box = detection.bbox;
            const ImVec2 box_min = map(cv::Point2f(box.tl()));
            const ImVec2 box_max = map(cv::Point2f(box.br()));
            draw->AddRect(box_min, box_max, kDetectionColor, 0.0f, 0, 2.0f);

            const bool named = names && detection.class_id >= 0 &&
                               static_cast<std::size_t>(detection.class_id) < names->size();
            char label[160];
            std::snprintf(label, sizeof(label), "%s %.2f",
                          named ? (*names)[static_cast<std::size_t>(detection.class_id)].c_str()
                                : ("class " + std::to_string(detection.class_id)).c_str(),
                          static_cast<double>(detection.confidence));
            const ImVec2 text_size = ImGui::CalcTextSize(label);
            const ImVec2 label_min(box_min.x, box_min.y - text_size.y - 2.0f);
            draw->AddRectFilled(label_min,
                                ImVec2(label_min.x + text_size.x + 4.0f, box_min.y),
                                kDetectionColor);
            draw->AddText(ImVec2(label_min.x + 2.0f, label_min.y + 1.0f), IM_COL32(0, 0, 0, 255),
                          label);
        }
        if (result_.target) {
            const cv::Rect& box = result_.target->bbox;
            draw->AddRect(map(cv::Point2f(box.tl())), map(cv::Point2f(box.br())), kTargetColor,
                          0.0f, 0, 3.0f);
            const ImVec2 center = map(cv::Point2f(result_.target->center));
            draw->AddLine(reference, center, kTargetColor, 2.0f);
            draw->AddCircleFilled(center, 4.0f * ui_scale_, kTargetColor);
        }
        draw->PopClipRect();
    }

    DetectionSession& session_;
    LogBuffer& log_;
    PreviewTexture preview_;
    float ui_scale_;
    std::string registry_error_;  // models.json or presets.json did not load
    std::string app_error_;       // capture start, region and preview failures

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

    int frames_in_window_ = 0;
    Clock::time_point fps_window_start_ = Clock::now();
    double delivered_fps_ = 0.0;
    std::uint64_t log_seen_ = 0;
    std::uint64_t frames_captured_ = 0;
    std::uint64_t frames_processed_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
    Options options;
    const ParseResult parsed = parse_args(argc, argv, options);
    if (parsed != ParseResult::run) {
        print_usage(argv[0]);
        return parsed == ParseResult::help ? 0 : 2;
    }

    // Before any thread starts: ModelSwitcher's worker logs too.
    auto log = std::make_shared<LogBuffer>(500);
    spdlog::default_logger()->sinks().push_back(log);

    // A registry that does not load is reported in the window, not fatal.
    std::vector<ModelEntry> models;
    std::vector<Preset> presets;
    std::string registry_error;
    try {
        models = load_models(options.models_path);
        std::error_code ec;
        if (options.presets_given || std::filesystem::exists(options.presets_path, ec)) {
            presets = load_presets(options.presets_path, models);
        } else {
            spdlog::info("no {}: running without presets", options.presets_path);
        }
    } catch (const std::exception& e) {
        registry_error = e.what();
        spdlog::error("{}", registry_error);
    }

    // Physical pixels for the window, GetSystemMetrics and the capture region.
    ImGui_ImplWin32_EnableDpiAwareness();
    const float ui_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(
        ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));

    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_CLASSDC;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = ::GetModuleHandleW(nullptr);
    window_class.lpszClassName = L"force-app";
    ::RegisterClassExW(&window_class);
    HWND hwnd = ::CreateWindowW(window_class.lpszClassName, L"force-app", WS_OVERLAPPEDWINDOW, 100,
                                100, static_cast<int>(1400 * ui_scale),
                                static_cast<int>(860 * ui_scale), nullptr, nullptr,
                                window_class.hInstance, nullptr);

    int exit_code = 0;
    {
        Graphics graphics;
        if (!graphics.create(hwnd)) {
            ::DestroyWindow(hwnd);
            ::UnregisterClassW(window_class.lpszClassName, window_class.hInstance);
            return 1;
        }
        ::ShowWindow(hwnd, SW_SHOWDEFAULT);
        ::UpdateWindow(hwnd);

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.IniFilename = nullptr;
        ImGui::StyleColorsDark();
        ImGuiStyle& style = ImGui::GetStyle();
        style.ScaleAllSizes(ui_scale);
#if IMGUI_VERSION_NUM >= 19200
        style.FontScaleDpi = ui_scale;
#else
        io.FontGlobalScale = ui_scale;
#endif
        ImGui_ImplWin32_Init(hwnd);
        ImGui_ImplDX11_Init(graphics.device.Get(), graphics.context.Get());

        {
            // Destroyed before the graphics device and ImGui: the session
            // joins ModelSwitcher's worker, the app releases its texture.
            DetectionSession session(std::move(models), std::move(presets));
            if (!options.preset_name.empty()) {
                session.select_preset(options.preset_name);
            } else if (!options.model_id.empty()) {
                session.select_model(options.model_id);
            }
            App app(session, *log, graphics, ui_scale, registry_error);
            if (options.start_capture) {
                app.start();
            }

            const Clock::time_point started = Clock::now();
            std::uint64_t iterations = 0;
            bool done = false;
            while (!done) {
                ++iterations;
                if (options.exit_after_s > 0.0 && seconds_since(started) >= options.exit_after_s) {
                    spdlog::info("{}", app.summary(seconds_since(started), iterations));
                    break;
                }
                // 1. UI input.
                MSG msg;
                while (::PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
                    ::TranslateMessage(&msg);
                    ::DispatchMessageW(&msg);
                    if (msg.message == WM_QUIT) {
                        done = true;
                    }
                }
                if (done) {
                    break;
                }

                // 2 and 3: model swap, capture, detection. Also while
                // minimized; grab() then paces the loop.
                app.update();

                // 4. Draw, unless the window cannot be seen.
                if (graphics.occluded &&
                    graphics.swap_chain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
                    if (!app.capturing()) {
                        ::Sleep(10);  // nothing else paces the loop
                    }
                    continue;
                }
                graphics.occluded = false;
                if (g_resize_width != 0 && g_resize_height != 0) {
                    graphics.resize(g_resize_width, g_resize_height);
                    g_resize_width = g_resize_height = 0;
                }

                ImGui_ImplDX11_NewFrame();
                ImGui_ImplWin32_NewFrame();
                ImGui::NewFrame();
                app.draw();
                ImGui::Render();

                const float clear[4] = {0.08f, 0.08f, 0.09f, 1.0f};
                ID3D11RenderTargetView* target = graphics.target.Get();
                graphics.context->OMSetRenderTargets(1, &target, nullptr);
                graphics.context->ClearRenderTargetView(target, clear);
                ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
                const HRESULT hr = graphics.swap_chain->Present(1, 0);  // vsync paces the loop
                graphics.occluded = (hr == DXGI_STATUS_OCCLUDED);
                if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
                    spdlog::critical("the display device was removed (hr=0x{:08X})",
                                     static_cast<std::uint32_t>(hr));
                    exit_code = 1;
                    done = true;
                }
            }
        }

        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(window_class.lpszClassName, window_class.hInstance);
    return exit_code;
}
