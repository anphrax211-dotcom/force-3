#include "app.hpp"

#include "json_export.hpp"

#include "model_registry.hpp"

#include <imgui.h>
#include <opencv2/imgcodecs.hpp>
#include <spdlog/spdlog.h>

#include <dwmapi.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using Clock = App::Clock;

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

std::string quoted(const std::string& text) { return "'" + text + "'"; }

// One "label: value" row of a two-column table.
void table_row(const char* label, const std::string& value) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextColored(kDimColor, "%s", label);
    ImGui::TableNextColumn();
    ImGui::TextWrapped("%s", value.c_str());
}

// Wrapped colored text.
void colored_text(const ImVec4& color, const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

std::tm local_time(std::time_t time) {
    std::tm local{};
    localtime_s(&local, &time);
    return local;
}

}  // namespace

App::App(DetectionSession& session, LogBuffer& log, ID3D11Device* device,
         ID3D11DeviceContext* context, HWND hwnd, float ui_scale, RegistryFiles files,
         std::string registry_error)
    : session_(session),
      log_(log),
      preview_(device, context),
      hwnd_(hwnd),
      ui_scale_(ui_scale),
      files_(std::move(files)),
      registry_error_(std::move(registry_error)) {
    const cv::Size desktop = desktop_size();
    region_edit_ = centered_region(cv::Point(desktop.width / 2, desktop.height / 2),
                                   cv::Size(kDefaultRegionSize, kDefaultRegionSize), desktop);
    reference_xy_[0] = desktop.width / 2;
    reference_xy_[1] = desktop.height / 2;
}

void App::update() {
    // 2. Frame boundary: no infer() is running, so a finished build can be
    // swapped in here. Its preset may bring a capture region.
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
    // The point targets are measured from, in the frame's coordinates: the
    // frame's pixel (0, 0) is the region's top-left corner.
    const cv::Point reference = screen_to_frame(reference_screen(), frame_region_);
    // A static screen delivers no frame, but the result must still follow a
    // model swap, a preset, a slider or the classes: run the held frame again
    // then.
    if (new_frame || !session_.is_current(result_) || reference != result_.reference) {
        result_ = session_.process(frame_, reference);
        ++frames_processed_;
    }
}

void App::draw() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("force-app", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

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

std::string App::summary(double seconds, std::uint64_t iterations) const {
    const ActiveModel* active = session_.active();
    char text[256];
    std::snprintf(text, sizeof(text),
                  "force-app ran %.1f s: %llu loop iterations, %llu frames captured, %llu "
                  "processed; model %s; preset %s; ",
                  seconds, static_cast<unsigned long long>(iterations),
                  static_cast<unsigned long long>(frames_captured_),
                  static_cast<unsigned long long>(frames_processed_),
                  active ? quoted(active->entry.id).c_str() : "none",
                  session_.preset() ? session_.preset()->name.c_str() : "none");
    std::string line = std::string(text) + "capture " + to_string(status());
    if (!result_.ran) {
        line += "; detection not run";
    } else {
        line += "; last result " + std::to_string(result_.detections.size()) + " detections, " +
                (result_.target ? "a target" : "no target");
    }
    for (const std::string* error : {&registry_error_, &app_error_, &session_.last_error()}) {
        if (!error->empty()) {
            line += "; error: " + *error;
        }
    }
    return line;
}

// ---- State ---------------------------------------------------------------

cv::Size App::desktop_size() const {
    if (capture_ && capture_->get_desktop_width() > 0) {
        return {capture_->get_desktop_width(), capture_->get_desktop_height()};
    }
    // The process is DPI aware, so these are physical pixels, as Desktop
    // Duplication's.
    return {::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN)};
}

// The screen point targets are measured from: the primary monitor's center,
// or a point given in the UI.
cv::Point App::reference_screen() const {
    if (custom_reference_) {
        return {reference_xy_[0], reference_xy_[1]};
    }
    const cv::Size desktop = desktop_size();
    return {desktop.width / 2, desktop.height / 2};
}

// force reports lost access (resolution changes, UAC, full-screen
// applications) through its log and recovers by itself; the log buffer keeps
// the last such report.
CaptureStatus App::status() const {
    return capture_status(capture_ != nullptr, capture_started_, last_frame_time_,
                          log_.capture_issue(), Clock::now());
}

ScreenRegion App::region_in_use() const {
    return capture_ ? from_capture(capture_->get_region()) : region_edit_;
}

std::optional<ScreenRegion> App::window_rect() const {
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

// ---- Actions -------------------------------------------------------------

void App::start_capture() {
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

void App::stop_capture() {
    capture_.reset();
    delivered_fps_ = 0.0;
}

// Through ScreenCapture::set_region() while capturing; otherwise kept for the
// next start.
void App::apply_region(const ScreenRegion& region) {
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

// Reads models.json and presets.json again. If either fails, the lists in
// use stay. The running model and preset are not touched.
void App::reload_registry() {
    try {
        std::vector<ModelEntry> models = load_models(files_.models);
        std::vector<Preset> presets;
        std::error_code ec;
        if (files_.presets_required || std::filesystem::exists(files_.presets, ec)) {
            presets = load_presets(files_.presets, models);
        }
        session_.replace_registry(std::move(models), std::move(presets));
        registry_error_.clear();
        notice_ = "Reloaded " + files_.models + " and " + files_.presets + ".";
    } catch (const std::exception& e) {
        registry_error_ = std::string("reload failed, the previous lists stay: ") + e.what();
        spdlog::error("{}", registry_error_);
    }
}

// A presets.json entry with the current settings, on the clipboard. The file
// itself is not written: rewriting it would drop its formatting and any keys
// the loader does not know.
void App::copy_preset() {
    const ActiveModel* active = session_.active();
    if (!active) {
        return;
    }
    const std::string name =
        preset_name_[0] != '\0' ? std::string(preset_name_) : active->entry.id + "-custom";
    const bool by_name = active->detector->class_name_source() != ClassNameSource::Generated;
    std::optional<ScreenRegion> region;
    if (preset_with_region_) {
        region = region_in_use();
    }
    const std::string json =
        to_json(make_preset(name, active->entry.id, session_.tuning(), session_.classes(),
                            active->detector->class_names(), by_name, region));
    ImGui::SetClipboardText(json.c_str());
    spdlog::info("preset copied to the clipboard: {}", json);
    notice_ = "Copied preset '" + name + "'. Paste it into the \"presets\" list of " +
              files_.presets + ", then Reload.";
}

// The frame as captured (no overlay) as a PNG, and the settings and result
// as JSON next to it, in .\snapshots.
void App::save_snapshot() {
    if (frame_.empty()) {
        return;
    }
    const std::tm now = local_time(std::time(nullptr));
    char stamp[32];
    char time_text[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &now);
    std::strftime(time_text, sizeof(time_text), "%Y-%m-%d %H:%M:%S", &now);
    const std::string stem =
        std::string("snapshot-") + stamp + "-" + std::to_string(++snapshot_count_);
    try {
        const std::filesystem::path folder = std::filesystem::absolute("snapshots");
        std::filesystem::create_directories(folder);
        const std::filesystem::path image = folder / (stem + ".png");
        if (!cv::imwrite(image.string(), frame_)) {
            throw std::runtime_error("cv::imwrite could not write " + image.string());
        }

        SnapshotInfo info;
        info.time = time_text;
        info.image = image.filename().string();
        info.region = frame_region_;
        info.reference_screen = reference_screen();
        info.tuning = result_.tuning;
        const ActiveModel* active = session_.active();
        // Names only for a result of the model now active.
        if (active && result_.model_generation == session_.model_generation()) {
            info.model_id = active->entry.id;
            info.model_path = active->entry.path;
            info.class_names = active->detector->class_names();
        }
        if (session_.preset()) {
            info.preset = session_.preset()->name;
        }
        const std::filesystem::path json_path = folder / (stem + ".json");
        std::ofstream json(json_path, std::ios::binary);
        json << snapshot_json(info, result_);
        json.close();
        if (!json) {
            throw std::runtime_error("could not write " + json_path.string());
        }
        notice_ = "Saved " + image.string() + " and " + json_path.filename().string() + ".";
        spdlog::info("snapshot saved: {} and {}", image.string(), json_path.filename().string());
    } catch (const std::exception& e) {
        app_error_ = std::string("snapshot not saved: ") + e.what();
        spdlog::error("{}", app_error_);
    }
}

void App::count_frame() {
    const Clock::time_point now = Clock::now();
    ++frames_in_window_;
    const double elapsed = std::chrono::duration<double>(now - fps_window_start_).count();
    if (elapsed >= 1.0) {
        delivered_fps_ = frames_in_window_ / elapsed;
        frames_in_window_ = 0;
        fps_window_start_ = now;
    }
}

// ---- UI sections ---------------------------------------------------------

void App::draw_capture_controls() {
    if (!capture_) {
        if (ImGui::Button("Start capture", ImVec2(-FLT_MIN, 0.0f))) {
            start_capture();
        }
    } else if (ImGui::Button("Stop capture", ImVec2(-FLT_MIN, 0.0f))) {
        stop_capture();
    }

    const CaptureStatus state = status();
    switch (state.state) {
        case CaptureStatus::State::stopped:
            ImGui::TextColored(kDimColor, "Capture stopped");
            break;
        case CaptureStatus::State::starting:
            ImGui::Text("Capture starting...");
            break;
        case CaptureStatus::State::interrupted:
            ImGui::TextColored(kWarningColor, "Capture interrupted %.0f s ago; force is retrying:",
                               state.seconds);
            colored_text(kWarningColor, state.issue);
            break;
        case CaptureStatus::State::idle:
            ImGui::TextColored(kGoodColor, "Capturing; nothing changed in the region for %.0f s",
                               state.seconds);
            break;
        case CaptureStatus::State::running:
            ImGui::TextColored(kGoodColor, "Capturing: %.0f frames/s, wait %.1f ms, copy %.1f ms",
                               delivered_fps_, capture_->get_avg_wait_ms(),
                               capture_->get_avg_copy_ms());
            break;
    }

    // The preview inside the captured region captures itself: every frame
    // differs, and the detector sees its own overlay.
    const std::optional<ScreenRegion> window = window_rect();
    if (window && overlaps(*window, region_in_use())) {
        colored_text(kWarningColor,
                     capture_ ? "This window overlaps the capture region, so the preview "
                                "captures itself. Move the window off the region (or to another "
                                "monitor), or move the region."
                              : "This window overlaps the capture region: once started, the "
                                "preview would capture itself. Move the window or the region.");
    }
    ImGui::Separator();
}

void App::draw_model_controls() {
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
    const std::string preset_preview =
        current ? current->name + (session_.preset_modified() ? " (edited)" : "")
                : std::string("(none)");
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
    if (ImGui::Button("Reload")) {
        reload_registry();
    }
    ImGui::SameLine();
    ImGui::TextColored(kDimColor, "%s, %s", files_.models.c_str(), files_.presets.c_str());

    if (const std::optional<DetectionSession::Pending>& pending = session_.pending()) {
        ImGui::TextColored(kWarningColor, "Building %s (%.1f s); %s keeps running",
                           pending->what.c_str(), seconds_since(pending->since),
                           active ? quoted(active->entry.id).c_str() : "nothing");
    }
    ImGui::Separator();
}

void App::draw_errors() {
    const auto line_with_dismiss = [](const char* id, const ImVec4& color,
                                      const std::string& text) {
        ImGui::PushID(id);
        colored_text(color, text);
        const bool dismiss = ImGui::SmallButton("Dismiss");
        ImGui::PopID();
        return dismiss;
    };
    if (!registry_error_.empty()) {
        colored_text(kErrorColor, registry_error_);
    }
    // A failed build: the current model keeps running.
    if (!session_.last_error().empty() &&
        line_with_dismiss("session", kErrorColor, session_.last_error())) {
        session_.clear_error();
    }
    if (!app_error_.empty() && line_with_dismiss("app", kErrorColor, app_error_)) {
        app_error_.clear();
    }
    if (!notice_.empty() && line_with_dismiss("notice", kGoodColor, notice_)) {
        notice_.clear();
    }
}

void App::draw_tuning() {
    if (!ImGui::CollapsingHeader("Detection", ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    Tuning& tuning = session_.tuning();
    ImGui::SliderFloat("conf", &tuning.conf, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SliderFloat("iou", &tuning.iou, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    const cv::Size desktop = desktop_size();
    ImGui::SliderInt("max distance", &tuning.max_distance, -1,
                     std::max(desktop.width, desktop.height),
                     tuning.max_distance < 0 ? "auto" : "%d px", ImGuiSliderFlags_AlwaysClamp);
    ImGui::TextColored(kDimColor, "max distance -1 (auto): half the shorter side of the frame");
    draw_classes();

    const ActiveModel* active = session_.active();
    if (active) {
        ImGui::Spacing();
        const std::string hint = active->entry.id + "-custom";
        ImGui::SetNextItemWidth(160.0f * ui_scale_);
        ImGui::InputTextWithHint("##preset_name", hint.c_str(), preset_name_,
                                 sizeof(preset_name_));
        ImGui::SameLine();
        if (ImGui::Button("Copy as preset")) {
            copy_preset();
        }
        ImGui::SameLine();
        ImGui::Checkbox("with region", &preset_with_region_);
    }
}

// The active model's classes, as checkboxes. ClassFilter cannot hold an
// empty list, so the last checked class cannot be unchecked.
void App::draw_classes() {
    const ActiveModel* active = session_.active();
    if (!active) {
        return;
    }
    const std::vector<std::string>& names = active->detector->class_names();
    const int count = static_cast<int>(names.size());
    if (count == 0) {
        return;
    }
    bool all = session_.classes().all();
    if (ImGui::Checkbox("All classes", &all)) {
        if (all) {
            session_.set_target_classes(ClassFilter());
        } else {
            // Every class, listed: uncheck the ones not wanted.
            std::vector<int> ids(static_cast<std::size_t>(count));
            for (int id = 0; id < count; ++id) {
                ids[static_cast<std::size_t>(id)] = id;
            }
            session_.set_target_classes(ClassFilter(std::move(ids)));
        }
    }
    if (session_.classes().all()) {
        return;
    }
    const float rows = static_cast<float>(std::min(count, 8));
    ImGui::BeginChild("classes",
                      ImVec2(0.0f, rows * ImGui::GetFrameHeightWithSpacing() +
                                       ImGui::GetStyle().WindowPadding.y * 2.0f),
                      ImGuiChildFlags_Borders);
    for (int id = 0; id < count; ++id) {
        const std::vector<int>& ids = session_.classes().ids();
        bool checked = std::binary_search(ids.begin(), ids.end(), id);
        const bool last = checked && ids.size() == 1;
        const std::string label =
            names[static_cast<std::size_t>(id)] + " (" + std::to_string(id) + ")##class";
        ImGui::PushID(id);
        ImGui::BeginDisabled(last);
        if (ImGui::Checkbox(label.c_str(), &checked)) {
            std::vector<int> next = ids;
            if (checked) {
                next.push_back(id);
            } else {
                next.erase(std::remove(next.begin(), next.end(), id), next.end());
            }
            session_.set_target_classes(ClassFilter(std::move(next)));
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void App::draw_region_controls() {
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
                                     cv::Size(region_edit_.width, region_edit_.height), desktop));
    }
    if (capture_) {
        const ScreenRegion active = from_capture(capture_->get_region());
        ImGui::TextColored(active == region_edit_ ? kDimColor : kWarningColor, "Capturing %s%s",
                           region_text(active).c_str(),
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
void App::draw_status() {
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
        table_row("preset", fields->preset + (session_.preset_modified() ? " (edited)" : ""));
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

void App::draw_log() {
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

void App::draw_preview() {
    if (frame_.empty() || preview_.view() == nullptr) {
        ImGui::TextColored(kDimColor, capture_ ? "Waiting for the first frame..."
                                               : "Start the capture to see the preview.");
        return;
    }

    if (ImGui::SmallButton("Save snapshot")) {
        save_snapshot();
    }
    ImGui::SameLine();

    // One line above the image: what this frame's result says.
    const ScreenRegion& region = frame_region_;
    std::string line = std::to_string(frame_.cols) + "x" + std::to_string(frame_.rows) + " at (" +
                       std::to_string(region.left) + ", " + std::to_string(region.top) + ")";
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
                          result_.target->center.x, result_.target->center.y, screen.x, screen.y);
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
    const PreviewLayout layout =
        fit_preview(frame_.size(), cv::Size2f(available.x, available.y), kMaxPreviewScale);
    if (layout.scale <= 0.0f) {
        return;
    }
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    const ImVec2 top_left(cursor.x + layout.origin.x, cursor.y + layout.origin.y);
    const ImVec2 bottom_right(top_left.x + layout.size.width, top_left.y + layout.size.height);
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
    draw->AddLine(ImVec2(reference.x - arm, reference.y), ImVec2(reference.x + arm, reference.y),
                  kReferenceColor, 1.5f);
    draw->AddLine(ImVec2(reference.x, reference.y - arm), ImVec2(reference.x, reference.y + arm),
                  kReferenceColor, 1.5f);

    // Names from the model that produced the result: after a swap the held
    // frame is processed again before it is drawn, so they match.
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
        const std::string name = named
                                     ? (*names)[static_cast<std::size_t>(detection.class_id)]
                                     : "class " + std::to_string(detection.class_id);
        char label[160];
        std::snprintf(label, sizeof(label), "%s %.2f", name.c_str(),
                      static_cast<double>(detection.confidence));
        const ImVec2 text_size = ImGui::CalcTextSize(label);
        const ImVec2 label_min(box_min.x, box_min.y - text_size.y - 2.0f);
        draw->AddRectFilled(label_min, ImVec2(label_min.x + text_size.x + 4.0f, box_min.y),
                            kDetectionColor);
        draw->AddText(ImVec2(label_min.x + 2.0f, label_min.y + 1.0f), IM_COL32(0, 0, 0, 255),
                      label);
    }
    if (result_.target) {
        const cv::Rect& box = result_.target->bbox;
        draw->AddRect(map(cv::Point2f(box.tl())), map(cv::Point2f(box.br())), kTargetColor, 0.0f,
                      0, 3.0f);
        const ImVec2 center = map(cv::Point2f(result_.target->center));
        draw->AddLine(reference, center, kTargetColor, 2.0f);
        draw->AddCircleFilled(center, 4.0f * ui_scale_, kTargetColor);
    }
    draw->PopClipRect();
}
