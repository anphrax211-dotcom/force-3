#include "app.hpp"

#include "json_export.hpp"
#include "theme.hpp"
#include "widgets.hpp"

#include "model_registry.hpp"

#include <imgui.h>
#include <opencv2/imgcodecs.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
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
// The FOV circle's radius at startup, in screen pixels: a 640x640 capture
// without stretch. A preset can change it.
constexpr int kDefaultFovRadius = 320;
constexpr int kMinFovRadius = 8;
// While the FOV is resized, the capture region follows at most this often:
// each set_region() makes force log a line and recreate its staging copy.
constexpr auto kRegionFollowInterval = std::chrono::milliseconds(250);
// Preview images are scaled up to at most this factor to fill the panel.
constexpr float kMaxPreviewScale = 2.0f;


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
    ImGui::TextColored(palette().dim, "%s", label);
    ImGui::TableNextColumn();
    ImGui::PushStyleColor(ImGuiCol_Text, palette().soft);
    ImGui::TextWrapped("%s", value.c_str());
    ImGui::PopStyleColor();
}

// Wrapped colored text.
void colored_text(const ImVec4& color, const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

// Common game resolutions for stretching.
struct GameSize {
    int width;
    int height;
    const char* label;
};
constexpr GameSize kGameSizes[] = {
    {1920, 1440, "1920 x 1440   4:3"}, {1440, 1080, "1440 x 1080   4:3"},
    {1280, 1024, "1280 x 1024   5:4"}, {1280, 960, "1280 x 960   4:3"},
    {1024, 768, "1024 x 768   4:3"},   {1728, 1080, "1728 x 1080   16:10"},
    {1680, 1050, "1680 x 1050   16:10"}, {1600, 900, "1600 x 900   16:9"},
    {1280, 720, "1280 x 720   16:9"},
};

int listed_game_size(cv::Size size) {
    for (std::size_t i = 0; i < std::size(kGameSizes); ++i) {
        if (kGameSizes[i].width == size.width && kGameSizes[i].height == size.height) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::string size_text(cv::Size size) {
    return std::to_string(size.width) + " x " + std::to_string(size.height);
}

// A property row of two numbers, width x height. `target` takes them when a
// field is left after an edit, clamped to 1..16384.
void size_row(const char* label, const char* id, int* edit, cv::Size& target) {
    ui::field(label);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float width = std::max(1.0f, (ImGui::GetContentRegionAvail().x -
                                        ImGui::CalcTextSize("x").x - style.ItemSpacing.x * 2.0f) *
                                           0.5f);
    ImGui::PushID(id);
    ImGui::SetNextItemWidth(width);
    ImGui::InputInt("##width", &edit[0], 0, 0);
    bool done = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SameLine();
    ImGui::TextColored(palette().dim, "x");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(width);
    ImGui::InputInt("##height", &edit[1], 0, 0);
    done = ImGui::IsItemDeactivatedAfterEdit() || done;
    ImGui::PopID();
    if (done) {
        edit[0] = std::clamp(edit[0], 1, 16384);
        edit[1] = std::clamp(edit[1], 1, 16384);
        target = cv::Size(edit[0], edit[1]);
    }
}

// A faint, small, wrapped line in the value column, under a property row.
void row_note(const std::string& text, const ImVec4& color) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ui::field_label_width());
    ImGui::PushFont(nullptr, font_size::caption);
    colored_text(color, text);
    ImGui::PopFont();
}

void row_note(const std::string& text) { row_note(text, palette().faint); }

// An execution provider as the window names it: CPU, DirectML or CUDA.
std::string provider_label(const std::string& provider) {
    if (provider == "CPUExecutionProvider") {
        return "CPU";
    }
    if (provider == "DmlExecutionProvider") {
        return "DirectML";
    }
    if (provider == "CUDAExecutionProvider") {
        return "CUDA";
    }
    const std::size_t suffix = provider.find("ExecutionProvider");
    return suffix == std::string::npos ? provider : provider.substr(0, suffix);
}

std::tm local_time(std::time_t time) {
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &time);
#else
    localtime_r(&time, &local);
#endif
    return local;
}

}  // namespace

App::App(DetectionSession& session, LogBuffer& log, Platform& platform, float ui_scale,
         RegistryFiles files, std::string registry_error)
    : session_(session),
      log_(log),
      platform_(platform),
      ui_scale_(ui_scale),
      files_(std::move(files)),
      registry_error_(std::move(registry_error)) {
    const cv::Size desktop = desktop_size();
    resolution_.screen =
        desktop.width > 0 && desktop.height > 0 ? desktop : cv::Size(1920, 1080);
    screen_edit_[0] = game_edit_[0] = resolution_.screen.width;
    screen_edit_[1] = game_edit_[1] = resolution_.screen.height;
    // No preset is applied yet: start with a fixed FOV rather than the
    // largest one.
    if (session_.tuning().max_distance < 0) {
        session_.tuning().max_distance = kDefaultFovRadius;
    }
    reference_xy_[0] = desktop.width / 2;
    reference_xy_[1] = desktop.height / 2;
    region_edit_ = fov_capture_region();

    // DirectML first: it runs on any DirectX 12 GPU, NVIDIA's included.
    gpu_device_ = OnnxDetector::device_available("dml")    ? "dml"
                  : OnnxDetector::device_available("cuda") ? "cuda"
                                                           : "";
    spdlog::info("GPU in this ONNX Runtime build: {}",
                 gpu_device_ == "dml"    ? "DirectML"
                 : gpu_device_ == "cuda" ? "CUDA"
                                         : "none");
    set_device_choice(gpu_device_.empty() ? "cpu" : "gpu", false);
}

void App::set_device_choice(const std::string& choice, bool save) {
    device_choice_ = choice == "gpu" ? "gpu" : "cpu";
    session_.set_device(device_choice_ == "gpu" && !gpu_device_.empty() ? gpu_device_
                                                                        : std::string("cpu"));
    if (save) {
        device_setting_ = device_choice_;
        save_settings();
    }
}

void App::set_resolution(const Resolution& resolution) {
    resolution_ = resolution;
    screen_edit_[0] = resolution_.screen.width;
    screen_edit_[1] = resolution_.screen.height;
    if (is_scaled(resolution_)) {
        game_edit_[0] = resolution_.game.width;
        game_edit_[1] = resolution_.game.height;
        custom_game_ = custom_game_ || listed_game_size(resolution_.game) < 0;
    }
    save_settings();
}

void App::save_settings() {
    if (settings_path_.empty()) {
        return;
    }
    std::ofstream out(settings_path_, std::ios::binary | std::ios::trunc);
    out << to_json(AppSettings{resolution_, device_setting_});
    out.close();
    if (!out) {
        app_error_ = "could not save the settings to " + settings_path_;
        spdlog::error("{}", app_error_);
    }
}

void App::use_settings_file(std::string path) {
    settings_path_ = std::move(path);
    std::error_code ec;
    if (!std::filesystem::exists(settings_path_, ec)) {
        return;
    }
    try {
        std::ifstream in(settings_path_, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        const AppSettings loaded = settings_from_json(text);
        const std::string path_in_use = std::move(settings_path_);
        settings_path_.clear();  // loading is no reason to write the file
        set_resolution(loaded.resolution);
        if (!loaded.device.empty()) {
            device_setting_ = loaded.device;
            set_device_choice(loaded.device, false);
        }
        settings_path_ = path_in_use;
        spdlog::info("settings from {}: screen {}, game {}, device {}", settings_path_,
                     size_text(resolution_.screen),
                     is_scaled(resolution_)
                         ? size_text(resolution_.game) +
                               (resolution_.scaling == Scaling::black_bars ? ", black bars"
                                                                        : ", stretched")
                         : std::string("as the screen"),
                     loaded.device.empty() ? std::string("not chosen") : loaded.device);
    } catch (const std::exception& e) {
        app_error_ = settings_path_ + " did not load, the defaults stay: " + e.what();
        spdlog::error("{}", app_error_);
    }
}

void App::update() {
    // 2. Frame boundary: no infer() is running, so a finished build can be
    // swapped in here. Its preset may bring a capture region.
    session_.poll();
    if (std::optional<ScreenRegion> region = session_.take_region_request()) {
        take_preset_region(*region);
    }
    follow_fov();

    // 3. Capture and detect.
    bool new_frame = false;
    if (capture_ && capture_->grab(grabbed_)) {
        std::swap(frame_, grabbed_);
        ++frames_captured_;
        frame_region_ = capture_->region();
        last_frame_time_ = Clock::now();
        count_frame();
        new_frame = true;
        if (!platform_.upload_preview(frame_)) {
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
    if (new_frame || !session_.is_current(result_) || reference != result_.reference ||
        stretch() != result_.stretch) {
        result_ = session_.process(frame_, reference, stretch());
        ++frames_processed_;
    }
}

void App::draw() {
    const Palette& p = palette();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("force-app", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

    draw_header();

    // Two cards, as the site's: the controls, and the preview.
    const auto begin_card = [&](const char* id, ImVec2 size, ImGuiChildFlags flags) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, p.surface);
        ImGui::PushStyleColor(ImGuiCol_Border, p.border);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * ui_scale_, 16.0f * ui_scale_));
        ImGui::BeginChild(id, size, ImGuiChildFlags_Borders | flags);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
    };
    begin_card("controls", ImVec2(440.0f * ui_scale_, 0.0f), ImGuiChildFlags_ResizeX);
    draw_capture_controls();
    draw_errors();
    draw_model_controls();
    draw_tuning();
    draw_fov_controls();
    draw_resolution_controls();
    draw_advanced();
    draw_log();
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 14.0f * ui_scale_);
    begin_card("preview", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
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
    std::string line = std::string(text) + "FOV " + std::to_string(fov_radius()) + " px; capture " +
                       to_string(status());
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
    if (capture_) {
        const cv::Size size = capture_->desktop_size();
        if (size.width > 0) {
            return size;
        }
    }
    return platform_.desktop_size();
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
    return capture_ ? capture_->region() : region_edit_;
}

int App::fov_radius() const {
    const int max_distance = session_.tuning().max_distance;
    return max_distance >= 0 ? max_distance : fov_max_radius(desktop_size(), stretch());
}

ScreenRegion App::fov_capture_region() const {
    return fov_region(reference_screen(), fov_radius(), stretch(), desktop_size());
}

void App::follow_fov() {
    const ScreenRegion wanted = fov_capture_region();
    if (!capture_) {
        region_edit_ = wanted;
        return;
    }
    if (wanted == capture_->region() ||
        (rejected_region_ && *rejected_region_ == wanted && rejected_desktop_ == desktop_size())) {
        return;
    }
    const Clock::time_point now = Clock::now();
    if (fov_editing_ && now - region_applied_at_ < kRegionFollowInterval) {
        return;
    }
    region_applied_at_ = now;
    apply_region(wanted);
}

// The capture follows the FOV circle around the reference point, so of a
// preset's region only the size can count: it sets the radius when the
// preset has no max_distance. With one, max_distance sets it.
void App::take_preset_region(const ScreenRegion& region) {
    const std::optional<Preset>& preset = session_.preset();
    const std::string name = preset ? quoted(preset->name) : std::string("(none)");
    if (preset && !preset->max_distance) {
        const int radius = std::max(kMinFovRadius, fov_radius_of(region, stretch()));
        session_.tuning().max_distance = radius;
        spdlog::info("preset {}: region {} sets the FOV to {} px, around the reference point",
                     name, region_text(region), radius);
    } else {
        spdlog::info("preset {}: region {} not used: its max_distance sets the FOV", name,
                     region_text(region));
    }
}

// ---- Actions -------------------------------------------------------------

void App::start_capture() {
    try {
        region_edit_ = fov_capture_region();
        capture_ = platform_.start_capture(region_edit_, kGrabTimeoutMs);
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

// Through the capture's set_region() while capturing; otherwise kept for the
// next start.
void App::apply_region(const ScreenRegion& region) {
    region_edit_ = region;
    if (!capture_) {
        return;
    }
    try {
        capture_->set_region(region);
        rejected_region_.reset();
        app_error_.clear();
    } catch (const std::exception& e) {
        app_error_ = std::string("region ") + region_text(region) + " rejected: " + e.what();
        spdlog::error("{}", app_error_);
        rejected_region_ = region;
        rejected_desktop_ = desktop_size();
        region_edit_ = capture_->region();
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
    // No region: the capture follows the FOV circle, which max_distance sets.
    const std::string json =
        to_json(make_preset(name, active->entry.id, session_.tuning(), session_.classes(),
                            active->detector->class_names(), by_name, std::nullopt));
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

// The wordmark, then on the right the active model and the capture's state,
// as the site's live counter: a tag, then the numbers.
void App::draw_header() {
    const Palette& p = palette();
    const float top = ImGui::GetCursorPosY();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 2.0f * ui_scale_);
    ui::wordmark("FORCE-", "APP");
    const float bottom = ImGui::GetCursorPosY();
    const float row_height = bottom - top - ImGui::GetStyle().ItemSpacing.y;

    std::string model;
    if (const ActiveModel* active = session_.active()) {
        model = active->entry.id + " \xC2\xB7 " + provider_label(active->detector->provider());
    }

    const CaptureStatus state = status();
    const char* tag = "STOPPED";
    ui::Pill tag_kind = ui::Pill::neutral;
    ImU32 dot = IM_COL32(68, 68, 68, 255);
    char numbers[96] = "";
    switch (state.state) {
        case CaptureStatus::State::stopped:
            break;
        case CaptureStatus::State::starting:
            tag = "STARTING";
            dot = IM_COL32(197, 197, 197, 255);
            break;
        case CaptureStatus::State::interrupted:
            tag = "INTERRUPTED";
            tag_kind = ui::Pill::warning;
            dot = ImGui::GetColorU32(p.warning);
            std::snprintf(numbers, sizeof(numbers), "%.0f s ago", state.seconds);
            break;
        case CaptureStatus::State::idle:
            tag = "IDLE";
            dot = IM_COL32(197, 197, 197, 255);
            std::snprintf(numbers, sizeof(numbers), "no change for %.0f s", state.seconds);
            break;
        case CaptureStatus::State::running:
            tag = "LIVE";
            tag_kind = ui::Pill::light;
            dot = p.live;
            std::snprintf(numbers, sizeof(numbers),
                          "%.0f fps \xC2\xB7 wait %.1f ms \xC2\xB7 copy %.1f ms", delivered_fps_,
                          capture_->avg_wait_ms(), capture_->avg_copy_ms());
            break;
    }

    // Right-aligned: measure, then place.
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    float width = ui::pill_width(tag, true);
    if (numbers[0] != '\0') {
        width += spacing + ImGui::CalcTextSize(numbers).x;
    }
    if (!model.empty()) {
        width += spacing + ui::pill_width(model.c_str(), false) + spacing;
    }
    const float right = ImGui::GetWindowContentRegionMax().x;
    const float pill_height = ui::pill_height();
    ImGui::SetCursorPos(ImVec2(right - width, top + (row_height - pill_height) * 0.5f));
    if (!model.empty()) {
        ui::pill(model.c_str(), ui::Pill::on);
        ImGui::SameLine(0.0f, spacing * 2.0f);
    }
    if (numbers[0] != '\0') {
        ImGui::SetCursorPosY(top + (row_height - ImGui::GetTextLineHeight()) * 0.5f);
        ImGui::TextColored(p.dim, "%s", numbers);
        ImGui::SameLine(0.0f, spacing);
        ImGui::SetCursorPosY(top + (row_height - pill_height) * 0.5f);
    }
    ui::pill(tag, tag_kind, dot);
    ImGui::SetCursorPosY(bottom + 4.0f * ui_scale_);
}

void App::draw_capture_controls() {
    const ImVec2 size(-FLT_MIN, ImGui::GetFrameHeight() + 10.0f * ui_scale_);
    if (!capture_) {
        if (ui::primary_button("Start capture", size)) {
            start_capture();
        }
    } else if (ui::danger_button("Stop capture", size)) {
        stop_capture();
    }

    const CaptureStatus state = status();
    if (state.state == CaptureStatus::State::interrupted) {
        char text[512];
        std::snprintf(text, sizeof(text), "Capture interrupted %.0f s ago; force is retrying: %s",
                      state.seconds, state.issue.c_str());
        ui::callout("interrupted", ui::Callout::warning, text);
    } else if (state.state == CaptureStatus::State::starting) {
        ImGui::TextColored(palette().dim, "Capture starting...");
    }

    // The preview inside the captured region captures itself: every frame
    // differs, and the detector sees its own overlay.
    const std::optional<ScreenRegion> window = platform_.window_rect();
    if (window && overlaps(*window, region_in_use())) {
        ui::callout("overlap", ui::Callout::warning,
                    capture_ ? "This window overlaps the capture region, so the preview "
                               "captures itself. Move the window off the region (or to another "
                               "monitor), or move the region."
                             : "This window overlaps the capture region: once started, the "
                               "preview would capture itself. Move the window or the region.");
    }
}

void App::draw_model_controls() {
    if (!ui::section("Model")) {
        return;
    }
    const ActiveModel* active = session_.active();
    const std::string model_preview =
        active ? (active->entry.name == active->entry.id
                      ? active->entry.id
                      : active->entry.name + " (" + active->entry.id + ")")
               : std::string("(none)");
    ui::field("Model");
    if (ImGui::BeginCombo("##model", model_preview.c_str())) {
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

    // The preset, then two icon buttons: copy the current settings as a
    // preset, and read the files again.
    const std::optional<Preset>& current = session_.preset();
    const std::string preset_preview =
        current ? current->name + (session_.preset_modified() ? " (edited)" : "")
                : std::string("(none)");
    ui::field("Preset");
    const float side = ImGui::GetFrameHeight();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(
        std::max(40.0f * ui_scale_, ImGui::GetContentRegionAvail().x - 2.0f * (side + spacing)));
    if (ImGui::BeginCombo("##preset", preset_preview.c_str())) {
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
    ImGui::SameLine();
    ImGui::BeginDisabled(active == nullptr);
    if (ui::icon_button("##copy_preset", ui::Icon::copy, "Copy the current settings as a preset")) {
        ImGui::OpenPopup("copy_preset");
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    const std::string reload_tip = "Read " + files_.models + " and " + files_.presets + " again";
    if (ui::icon_button("##reload", ui::Icon::reload, reload_tip.c_str())) {
        reload_registry();
    }
    draw_copy_popup();

    // Where models run. Without a GPU provider in this ONNX Runtime build
    // there is nothing to choose.
    ui::field("Device");
    const char* labels[] = {"CPU", gpu_device_ == "cuda"  ? "GPU (CUDA)"
                                   : gpu_device_ == "dml" ? "GPU (DirectML)"
                                                          : "GPU"};
    int device = device_choice_ == "gpu" && !gpu_device_.empty() ? 1 : 0;
    ImGui::BeginDisabled(gpu_device_.empty());
    if (ui::segmented("##device", labels, 2, &device)) {
        set_device_choice(device == 1 ? "gpu" : "cpu");
    }
    ImGui::EndDisabled();

    // What the Active model panel used to list, down to the times.
    if (const std::optional<ActiveFields> fields = session_.active_fields()) {
        const std::string provider = active->detector->provider();
        char text[160];
        std::snprintf(text, sizeof(text),
                      "%s \xC2\xB7 built in %.0f ms \xC2\xB7 inference %.1f ms on average",
                      provider_label(provider).c_str(), fields->build_ms,
                      active->detector->get_avg_inference_ms());
        row_note(text);
        if (gpu_device_.empty()) {
            row_note("This ONNX Runtime build has no GPU support.");
        }
        const bool rebuilding = session_.pending() && session_.pending()->device_rebuild;
        if (device == 1 && provider == "CPUExecutionProvider" && !rebuilding) {
            row_note("The GPU did not start, so the model runs on the CPU. The log says why.",
                     palette().warning);
        }
    } else {
        row_note(gpu_device_.empty() ? "No model loaded: pick a model or a preset. This build "
                                       "has no GPU support: models run on the CPU."
                                     : "No model loaded: pick a model or a preset.");
    }

    if (const std::optional<DetectionSession::Pending>& pending = session_.pending()) {
        char text[256];
        std::snprintf(text, sizeof(text), "Building %s (%.1f s); %s keeps running",
                      pending->what.c_str(), seconds_since(pending->since),
                      active ? quoted(active->entry.id).c_str() : "nothing");
        ui::callout("pending", ui::Callout::info, text);
    }
}

// The name for Copy as preset, asked for in a small popup. Called right after
// the reload button: the popup opens under the Preset row, right-aligned with it.
void App::draw_copy_popup() {
    const ImVec2 row_end = ImGui::GetItemRectMax();
    ImGui::SetNextWindowPos(ImVec2(row_end.x, row_end.y + ImGui::GetStyle().ItemSpacing.y),
                            ImGuiCond_Appearing, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(300.0f * ui_scale_, 0.0f));
    if (!ImGui::BeginPopup("copy_preset")) {
        return;
    }
    const ActiveModel* active = session_.active();
    ui::eyebrow("Copy as preset", palette().dim);
    ImGui::Spacing();
    if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    const std::string hint = active ? active->entry.id + "-custom" : std::string("name");
    const bool entered =
        ImGui::InputTextWithHint("##preset_name", hint.c_str(), preset_name_,
                                 sizeof(preset_name_), ImGuiInputTextFlags_EnterReturnsTrue);
    if (ui::primary_button("Copy to clipboard", ImVec2(-FLT_MIN, 0.0f)) || entered) {
        copy_preset();
        ImGui::CloseCurrentPopup();
    }
    ImGui::PushFont(nullptr, font_size::caption);
    colored_text(palette().faint,
                 "The model, classes, confidence, iou and FOV. Paste it into the \"presets\" "
                 "list of " + std::filesystem::path(files_.presets).filename().string() +
                     ", then press reload.");
    ImGui::PopFont();
    ImGui::EndPopup();
}

void App::draw_errors() {
    if (!registry_error_.empty()) {
        ui::callout("registry", ui::Callout::error, registry_error_.c_str());
    }
    // A failed build: the current model keeps running.
    if (!session_.last_error().empty() &&
        ui::callout("session", ui::Callout::error, session_.last_error().c_str(), "Dismiss")) {
        session_.clear_error();
    }
    if (!app_error_.empty() &&
        ui::callout("app", ui::Callout::error, app_error_.c_str(), "Dismiss")) {
        app_error_.clear();
    }
    if (!notice_.empty() &&
        ui::callout("notice", ui::Callout::good, notice_.c_str(), "Dismiss")) {
        notice_.clear();
    }
}

void App::draw_tuning() {
    if (!ui::section("Detection")) {
        return;
    }
    Tuning& tuning = session_.tuning();
    ui::field("confidence");
    ui::slider_float("##conf", &tuning.conf, 0.0f, 1.0f, "%.2f");
    ImGui::SetItemTooltip("The confidence a detection needs to be shown");
    draw_classes();
}

// The active model's classes, in a dropdown: "All classes", then a checkbox
// for each. ClassFilter cannot hold an empty list, so the last checked class
// cannot be unchecked; checking every class is "All classes".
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
    const ClassFilter& filter = session_.classes();
    const auto name_of = [&](int id) {
        const std::string& name = names[static_cast<std::size_t>(id)];
        return name.empty() ? std::to_string(id) : name;
    };
    std::string preview = "All classes";
    if (!filter.all()) {
        const std::vector<int>& ids = filter.ids();
        if (ids.size() <= 2) {
            preview.clear();
            for (const int id : ids) {
                preview += (preview.empty() ? "" : ", ") + name_of(id);
            }
        } else {
            preview = std::to_string(ids.size()) + " of " + std::to_string(count) + " classes";
        }
    }

    ui::field("classes");
    // Tall enough for up to 10 rows, then it scrolls.
    const float rows = static_cast<float>(std::min(count + 1, 10));
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(0.0f, 0.0f),
        ImVec2(FLT_MAX, rows * ImGui::GetFrameHeightWithSpacing() +
                            ImGui::GetStyle().WindowPadding.y * 2.0f));
    if (!ImGui::BeginCombo("##classes", preview.c_str())) {
        return;
    }
    if (ImGui::Selectable("All classes", filter.all())) {
        session_.set_target_classes(ClassFilter());
    }
    for (int id = 0; id < count; ++id) {
        const ClassFilter& now = session_.classes();
        const bool all = now.all();
        const std::vector<int>& ids = now.ids();
        bool checked = all || std::binary_search(ids.begin(), ids.end(), id);
        const bool last = !all && checked && ids.size() == 1;
        const std::string label = name_of(id) + " (" + std::to_string(id) + ")##class";
        ImGui::PushID(id);
        ImGui::BeginDisabled(last);
        if (ui::checkbox(label.c_str(), &checked)) {
            std::vector<int> next;
            for (int other = 0; other < count; ++other) {
                const bool on = other == id ? checked
                                            : all || std::binary_search(ids.begin(), ids.end(), other);
                if (on) {
                    next.push_back(other);
                }
            }
            session_.set_target_classes(static_cast<int>(next.size()) == count
                                            ? ClassFilter()
                                            : ClassFilter(std::move(next)));
        }
        ImGui::EndDisabled();
        if (last) {
            ImGui::SetItemTooltip("One class has to stay on. Choose All classes to target every class.");
        }
        ImGui::PopID();
    }
    ImGui::EndCombo();
}

// The FOV circle: drag its map up or down, or use the slider. The capture
// region is the circle's bounding box around the reference point.
void App::draw_fov_controls() {
    if (!ui::section("FOV")) {
        fov_editing_ = false;
        return;
    }
    draw_fov_map();  // sets fov_editing_ while the map is dragged

    Tuning& tuning = session_.tuning();
    const bool automatic = tuning.max_distance < 0;
    const int max_radius = std::max(kMinFovRadius, fov_max_radius(desktop_size(), stretch()));
    int radius = fov_radius();
    ui::field("radius");
    if (ui::slider_int("##fov_radius", &radius, kMinFovRadius, max_radius,
                       automatic ? "auto, %d px" : "%d px")) {
        tuning.max_distance = radius;
    }
    fov_editing_ = fov_editing_ || ImGui::IsItemActive();

    if (!frame_.empty()) {
        const cv::Point in_frame = screen_to_frame(reference_screen(), frame_region_);
        if (!cv::Rect(0, 0, frame_.cols, frame_.rows).contains(in_frame)) {
            ui::callout("reference", ui::Callout::warning,
                        "The reference point is outside the captured region.");
        }
    }
}

// The screen as the player sees it, the capture region and the FOV circle
// on it. Dragging it up grows the circle, down shrinks it: the ring follows
// the pointer.
void App::draw_fov_map() {
    const Palette& p = palette();
    const cv::Size desktop = desktop_size();
    const Stretch stretch = this->stretch();
    const cv::Size picture = to_screen_size(desktop, stretch);
    // With black bars, the picture sits inside the screen.
    const bool bars = is_scaled(resolution_) && resolution_.scaling == Scaling::black_bars;
    const cv::Size screen(bars ? std::max(resolution_.screen.width, picture.width) : picture.width,
                          bars ? std::max(resolution_.screen.height, picture.height)
                               : picture.height);
    fov_editing_ = false;
    if (screen.width <= 0 || screen.height <= 0) {
        return;
    }
    const float available = ImGui::GetContentRegionAvail().x;
    const float k = std::min(available / static_cast<float>(screen.width),
                             190.0f * ui_scale_ / static_cast<float>(screen.height));
    const ImVec2 size(static_cast<float>(screen.width) * k, static_cast<float>(screen.height) * k);
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    const ImVec2 min(cursor.x + (available - size.x) * 0.5f, cursor.y);
    const ImVec2 max(min.x + size.x, min.y + size.y);

    ImGui::SetCursorScreenPos(min);
    ImGui::InvisibleButton("##fov_map", size);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    if (!active) {
        ImGui::SetItemTooltip(
            "%s %s%s. Only detections inside the circle can be the target.",
            capture_ ? "Capturing" : "Captures", region_text(fov_capture_region()).c_str(),
            stretch.identity() ? "" : " game pixels");
    }
    if (ImGui::IsItemActivated()) {
        fov_drag_start_ = fov_radius();
        fov_dragged_ = 0.0f;
    }
    const float delta = ImGui::GetIO().MouseDelta.y;
    if (active && delta != 0.0f) {
        fov_dragged_ -= delta / k;
        const int max_radius = std::max(kMinFovRadius, fov_max_radius(desktop, stretch));
        session_.tuning().max_distance = std::clamp(
            static_cast<int>(std::lround(static_cast<float>(fov_drag_start_) + fov_dragged_)),
            kMinFovRadius, max_radius);
    }
    if (hovered || active) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    }
    fov_editing_ = active;

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float rounding = ImGui::GetStyle().FrameRounding;
    draw->AddRectFilled(min, max, IM_COL32(3, 3, 3, 255), rounding);
    const ImVec2 picture_min(
        min.x + static_cast<float>(screen.width - picture.width) * 0.5f * k,
        min.y + static_cast<float>(screen.height - picture.height) * 0.5f * k);
    const ImVec2 picture_max(picture_min.x + static_cast<float>(picture.width) * k,
                             picture_min.y + static_cast<float>(picture.height) * k);
    draw->AddRectFilled(picture_min, picture_max, p.raised, bars ? 0.0f : rounding);
    // Thirds, faintly, so the map reads as a screen.
    const ImU32 grid = IM_COL32(255, 255, 255, 9);
    for (int i = 1; i < 3; ++i) {
        const float x = picture_min.x + (picture_max.x - picture_min.x) * static_cast<float>(i) / 3.0f;
        const float y = picture_min.y + (picture_max.y - picture_min.y) * static_cast<float>(i) / 3.0f;
        draw->AddLine(ImVec2(x, picture_min.y), ImVec2(x, picture_max.y), grid);
        draw->AddLine(ImVec2(picture_min.x, y), ImVec2(picture_max.x, y), grid);
    }

    const auto to_map = [&](double x, double y) {
        return ImVec2(picture_min.x + static_cast<float>(x * stretch.x) * k,
                      picture_min.y + static_cast<float>(y * stretch.y) * k);
    };
    draw->PushClipRect(min, max, true);
    const ScreenRegion region = fov_capture_region();
    const ImVec2 region_min = to_map(region.left, region.top);
    const ImVec2 region_max = to_map(region.left + region.width, region.top + region.height);
    draw->AddRectFilled(region_min, region_max, IM_COL32(255, 255, 255, 6), 3.0f * ui_scale_);
    draw->AddRect(region_min, region_max, IM_COL32(255, 255, 255, 46), 3.0f * ui_scale_);

    const cv::Point reference = reference_screen();
    const ImVec2 center = to_map(reference.x, reference.y);
    const float radius = static_cast<float>(fov_radius()) * k;
    draw->AddCircleFilled(center, radius, IM_COL32(255, 255, 255, 14));
    if (hovered || active) {
        draw->AddCircle(center, radius + 2.5f * ui_scale_, IM_COL32(197, 197, 197, 50), 0,
                        3.0f * ui_scale_);
    }
    draw->AddCircle(center, radius, ImGui::GetColorU32(p.detection), 0, 1.5f * ui_scale_);
    draw->AddCircleFilled(center, 2.5f * ui_scale_, p.target);
    draw->PopClipRect();
    draw->AddRect(min, max, hovered || active ? IM_COL32(64, 64, 64, 255) : p.border_strong,
                  rounding);

    // The radius, and how to change it.
    const float pad = 9.0f * ui_scale_;
    char text[32];
    std::snprintf(text, sizeof(text), "%d px", fov_radius());
    ImGui::PushFont(fonts().strong, 13.0f);
    draw->AddText(ImVec2(min.x + pad, min.y + pad * 0.8f), ImGui::GetColorU32(p.text), text);
    ImGui::PopFont();
    ImGui::PushFont(nullptr, font_size::caption);
    const char* hint = "drag up or down";
    const ImVec2 hint_size = ImGui::CalcTextSize(hint);
    draw->AddText(ImVec2(max.x - pad - hint_size.x, max.y - pad * 0.8f - hint_size.y),
                  ImGui::GetColorU32(hovered || active ? p.soft : p.faint), hint);
    ImGui::PopFont();
}

// The screen's real resolution and the game's, for a stretched game.
void App::draw_resolution_controls() {
    if (!ui::section("Resolution")) {
        return;
    }
    Resolution next = resolution_;

    ui::field("game");
    const bool scaled = is_scaled(resolution_);
    const int listed = scaled ? listed_game_size(resolution_.game) : -1;
    std::string current = "Same as screen";
    if (custom_game_ || (scaled && listed < 0)) {
        current = "Custom, " + size_text(scaled ? resolution_.game : resolution_.screen);
    } else if (listed >= 0) {
        current = kGameSizes[listed].label;
    }
    if (ImGui::BeginCombo("##game", current.c_str())) {
        if (ImGui::Selectable("Same as screen", !scaled && !custom_game_)) {
            next.game = cv::Size();
            custom_game_ = false;
        }
        for (int i = 0; i < static_cast<int>(std::size(kGameSizes)); ++i) {
            if (ImGui::Selectable(kGameSizes[i].label, !custom_game_ && listed == i)) {
                next.game = cv::Size(kGameSizes[i].width, kGameSizes[i].height);
                custom_game_ = false;
            }
        }
        if (ImGui::Selectable("Custom...", custom_game_)) {
            custom_game_ = true;
            const cv::Size from = scaled ? resolution_.game : resolution_.screen;
            game_edit_[0] = from.width;
            game_edit_[1] = from.height;
        }
        ImGui::EndCombo();
    }
    if (custom_game_) {
        size_row("", "game", game_edit_, next.game);
    }

    if (is_scaled(next)) {
        ui::field("scaling");
        static const char* const kScalings[] = {"Stretched", "Black bars"};
        int scaling = next.scaling == Scaling::black_bars ? 1 : 0;
        if (ui::segmented("scaling", kScalings, 2, &scaling)) {
            next.scaling = scaling == 1 ? Scaling::black_bars : Scaling::stretched;
        }
    }

    if (is_scaled(next)) {
        const Stretch shown = stretch_of(next);
        const int radius = fov_radius();
        char text[160];
        std::snprintf(text, sizeof(text),
                      "%.2fx across, %.2fx down: the circle is %ld x %ld game pixels.", shown.x,
                      shown.y, std::lround(2.0 * radius / shown.x),
                      std::lround(2.0 * radius / shown.y));
        row_note(text);
    }

    const cv::Size desktop = desktop_size();
    if (capture_ && is_scaled(resolution_) && desktop != resolution_.game) {
        const std::string text = "The desktop is " + size_text(desktop) + " now, not the game's " +
                                 size_text(resolution_.game) +
                                 ", so the circle is not round on the screen. Start the game, "
                                 "or change the game resolution.";
        ui::callout("resolution", ui::Callout::warning, text.c_str());
    }

    if (next != resolution_) {
        set_resolution(next);
    }
}

// Settings seldom changed, and the active model's details. Folded at start.
void App::draw_advanced() {
    if (!ui::section("Advanced", false)) {
        return;
    }
    const Palette& p = palette();
    Tuning& tuning = session_.tuning();
    ui::field("iou");
    ui::slider_float("##iou", &tuning.iou, 0.0f, 1.0f, "%.2f");
    ImGui::SetItemTooltip(
        "Boxes of one class that overlap more than this are merged into the most confident");
    row_note("How much boxes may overlap before duplicates merge. 0.45 is usual.");

    ImGui::Spacing();
    ui::field("reference");
    ui::checkbox("Custom point", &custom_reference_);
    if (custom_reference_) {
        ui::field("x, y (px)");
        ImGui::InputInt2("##reference", reference_xy_);
    }
    const cv::Point reference = reference_screen();
    row_note("The FOV circle's center, where targets are measured from: (" +
             std::to_string(reference.x) + ", " + std::to_string(reference.y) + ")" +
             (custom_reference_ ? "" : ", the monitor's center"));

    ImGui::Spacing();
    Resolution next = resolution_;
    size_row("screen", "screen", screen_edit_, next.screen);
    row_note("The monitor's real resolution, read at startup. Change it if the app "
             "started while a stretched game was running.");
    if (next != resolution_) {
        set_resolution(next);
    }

    ImGui::Spacing();
    ImGui::Spacing();
    ui::eyebrow("Active model", p.faint);
    ImGui::Spacing();
    draw_model_details();
}

// The active-model fields of the agreed log line.
void App::draw_model_details() {
    const std::optional<ActiveFields> fields = session_.active_fields();
    if (!fields) {
        ImGui::TextColored(palette().dim, "No model loaded: pick a model or a preset.");
        return;
    }
    if (ImGui::BeginTable("active", 2, ImGuiTableFlags_SizingFixedFit)) {
        // The values wrap, so their column must take the remaining width: a
        // fitted column would shrink to nothing around wrapped text.
        ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed,
                                ui::field_label_width() - ImGui::GetStyle().CellPadding.x * 2.0f);
        ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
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
    if (!ui::section("Log", false)) {
        return;
    }
    const Palette& p = palette();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, p.background);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ImGui::GetStyle().FrameRounding);
    ImGui::BeginChild("log", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PushFont(nullptr, font_size::caption);
    const bool at_bottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY();
    for (const LogBuffer::Entry& entry : log_.entries()) {
        const ImVec4 color = entry.level >= spdlog::level::err    ? p.error
                             : entry.level == spdlog::level::warn ? p.warning
                                                                  : p.dim;
        ImGui::TextColored(p.faint, "%s", entry.time.c_str());
        ImGui::SameLine();
        ImGui::TextColored(color, "%s", entry.text.c_str());
    }
    const std::uint64_t received = log_.received();
    if (received != log_seen_ && at_bottom) {
        ImGui::SetScrollHereY(1.0f);
    }
    log_seen_ = received;
    ImGui::PopFont();
    ImGui::EndChild();
}

// No frame yet: the site's video placeholder. Faint diagonal stripes, a
// round play badge, a title and an eyebrow.
void App::draw_empty_preview() {
    const Palette& p = palette();
    ImGui::Spacing();
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 available = ImGui::GetContentRegionAvail();
    const ImVec2 max(min.x + available.x, min.y + available.y);
    if (available.x < 1.0f || available.y < 1.0f) {
        return;
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float rounding = ImGui::GetStyle().FrameRounding;
    draw->AddRectFilled(min, max, p.raised, rounding);
    draw->PushClipRect(min, max, true);
    const float step = 16.0f * ui_scale_;
    for (float x = min.x - available.y; x < max.x; x += step) {
        draw->AddLine(ImVec2(x, max.y), ImVec2(x + available.y, min.y),
                      IM_COL32(255, 255, 255, 7), 5.0f * ui_scale_);
    }
    draw->PopClipRect();
    draw->AddRect(min, max, p.border, rounding);

    const ImVec2 center(min.x + available.x * 0.5f, min.y + available.y * 0.45f);
    const float radius = 34.0f * ui_scale_;
    draw->AddCircleFilled(center, radius, IM_COL32(20, 20, 20, 255));
    draw->AddCircle(center, radius, p.border_strong, 0, 1.0f);
    const float t = 10.0f * ui_scale_;
    draw->AddTriangleFilled(ImVec2(center.x - t * 0.6f, center.y - t),
                            ImVec2(center.x - t * 0.6f, center.y + t),
                            ImVec2(center.x + t, center.y), ImGui::GetColorU32(p.dim));

    const char* title = capture_ ? "Waiting for the first frame" : "Preview";
    const char* hint = capture_ ? "Capture starting" : "Press Start capture";
    ImGui::PushFont(fonts().strong, 17.0f);
    const ImVec2 title_size = ImGui::CalcTextSize(title);
    draw->AddText(ImVec2(center.x - title_size.x * 0.5f, center.y + radius + 18.0f * ui_scale_),
                  ImGui::GetColorU32(p.soft), title);
    ImGui::PopFont();
    const float hint_y = center.y + radius + 18.0f * ui_scale_ + title_size.y + 8.0f * ui_scale_;
    ImGui::SetCursorScreenPos(ImVec2(center.x - ui::eyebrow_width(hint) * 0.5f, hint_y));
    ui::eyebrow(hint, p.faint);
}

void App::draw_preview() {
    const Palette& p = palette();
    // One row above the image, as tall as a button: the title, then what
    // this frame's result says as pills, all centered on the row.
    const float row_top = ImGui::GetCursorPosY();
    const float row_height = ImGui::GetFrameHeight();
    ImGui::PushFont(fonts().strong, font_size::eyebrow);
    const float eyebrow_height = ImGui::GetTextLineHeight();
    ImGui::PopFont();
    ImGui::SetCursorPosY(row_top + (row_height - eyebrow_height) * 0.5f);
    ui::eyebrow("Preview", p.dim);

    const ImTextureID texture = platform_.preview_texture();
    if (frame_.empty() || texture == ImTextureID{}) {
        ImGui::SetCursorPosY(row_top + row_height + ImGui::GetStyle().ItemSpacing.y);
        draw_empty_preview();
        return;
    }

    // SameLine returns to the row's first item's top, so every pill sets
    // its own.
    const float pill_y = row_top + (row_height - ui::pill_height()) * 0.5f;
    const auto next_pill = [&](float gap) {
        ImGui::SameLine(0.0f, gap);
        ImGui::SetCursorPosY(pill_y);
    };
    const ScreenRegion& region = frame_region_;
    char text[160];
    next_pill(14.0f * ui_scale_);
    std::snprintf(text, sizeof(text), "%dx%d at (%d, %d)", frame_.cols, frame_.rows, region.left,
                  region.top);
    ui::pill(text, ui::Pill::neutral);
    const float gap = 8.0f * ui_scale_;
    if (!stretch().identity()) {
        next_pill(gap);
        const Stretch shown = stretch();
        if (shown.x == shown.y) {
            std::snprintf(text, sizeof(text), "scaled %.2fx", shown.x);
        } else if (shown.y == 1.0) {
            std::snprintf(text, sizeof(text), "stretched %.2fx across", shown.x);
        } else {
            std::snprintf(text, sizeof(text), "stretched %.2fx, %.2fx", shown.x, shown.y);
        }
        ui::pill(text, ui::Pill::neutral);
    }
    next_pill(gap);
    if (!result_.ran) {
        ui::pill(session_.active() ? "not run" : "no model", ui::Pill::warning);
    } else {
        std::snprintf(text, sizeof(text), "%.1f ms", result_.inference_ms);
        ui::pill(text, ui::Pill::on);
        next_pill(gap);
        std::snprintf(text, sizeof(text), "%zu detections", result_.detections.size());
        ui::pill(text, ui::Pill::on);
        next_pill(gap);
        if (result_.target) {
            const cv::Point screen = frame_to_screen(result_.target->center, region);
            std::snprintf(text, sizeof(text), "target (%d, %d) \xE2\x86\x92 screen (%d, %d)",
                          result_.target->center.x, result_.target->center.y, screen.x,
                          screen.y);
            ui::pill(text, ui::Pill::on, p.target);
        } else {
            ui::pill("no target", ui::Pill::neutral);
        }
    }
    if (!capture_) {
        next_pill(gap);
        ui::pill("stopped", ui::Pill::neutral);
    }
    const char* save = "Save snapshot";
    const float save_width =
        ImGui::CalcTextSize(save).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - save_width);
    ImGui::SetCursorPosY(row_top);
    if (ImGui::Button(save)) {
        save_snapshot();
    }
    ImGui::SetCursorPosY(row_top + row_height + ImGui::GetStyle().ItemSpacing.y * 2.0f);

    // Shown as the screen shows it: a stretched game's frame is stretched
    // here too, so the FOV circle is round.
    const Stretch stretch = result_.ran ? result_.stretch : this->stretch();
    const ImVec2 available = ImGui::GetContentRegionAvail();
    const PreviewLayout layout = fit_preview(to_screen_size(frame_.size(), stretch),
                                             cv::Size2f(available.x, available.y),
                                             kMaxPreviewScale);
    if (layout.scale <= 0.0f) {
        return;
    }
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    const ImVec2 top_left(cursor.x + layout.origin.x, cursor.y + layout.origin.y);
    const ImVec2 bottom_right(top_left.x + layout.size.width, top_left.y + layout.size.height);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float rounding = ImGui::GetStyle().FrameRounding;
    ImGui::SetCursorScreenPos(top_left);
    ImGui::Dummy(ImVec2(layout.size.width, layout.size.height));
    draw->AddImageRounded(texture, top_left, bottom_right, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                          IM_COL32_WHITE, rounding);

    // Overlays, in frame coordinates scaled onto the image.
    const float scale_x = layout.scale * static_cast<float>(stretch.x);
    const float scale_y = layout.scale * static_cast<float>(stretch.y);
    const auto map = [&](cv::Point2f point) {
        return ImVec2(top_left.x + point.x * scale_x, top_left.y + point.y * scale_y);
    };
    draw->PushClipRect(top_left, bottom_right, true);

    const ImVec2 reference = map(cv::Point2f(result_.reference));
    draw->AddCircle(reference, static_cast<float>(result_.max_distance) * layout.scale,
                    p.reference, 0, 1.25f * ui_scale_);
    const float arm = 9.0f * ui_scale_;
    for (const auto& [color, width] : {std::pair<ImU32, float>{p.detection_shadow, 3.5f},
                                       std::pair<ImU32, float>{IM_COL32_WHITE, 1.5f}}) {
        draw->AddLine(ImVec2(reference.x - arm, reference.y),
                      ImVec2(reference.x + arm, reference.y), color, width * ui_scale_);
        draw->AddLine(ImVec2(reference.x, reference.y - arm),
                      ImVec2(reference.x, reference.y + arm), color, width * ui_scale_);
    }

    // Names from the model that produced the result: after a swap the held
    // frame is processed again before it is drawn, so they match.
    const ActiveModel* active = session_.active();
    const std::vector<std::string>* names =
        active && result_.model_generation == session_.model_generation()
            ? &active->detector->class_names()
            : nullptr;
    const float box_rounding = 4.0f * ui_scale_;
    ImGui::PushFont(fonts().strong, font_size::caption);
    for (const Detection& detection : result_.detections) {
        const cv::Rect& box = detection.bbox;
        const ImVec2 box_min = map(cv::Point2f(box.tl()));
        const ImVec2 box_max = map(cv::Point2f(box.br()));
        draw->AddRect(box_min, box_max, p.detection_shadow, box_rounding, 0, 3.5f * ui_scale_);
        draw->AddRect(box_min, box_max, p.detection, box_rounding, 0, 1.5f * ui_scale_);

        const bool named = names && detection.class_id >= 0 &&
                           static_cast<std::size_t>(detection.class_id) < names->size();
        const std::string name = named
                                     ? (*names)[static_cast<std::size_t>(detection.class_id)]
                                     : "class " + std::to_string(detection.class_id);
        char score[16];
        std::snprintf(score, sizeof(score), "%.2f", static_cast<double>(detection.confidence));
        const ImVec2 name_size = ImGui::CalcTextSize(name.c_str());
        const ImVec2 score_size = ImGui::CalcTextSize(score);
        const float pad = 6.0f * ui_scale_;
        const float label_gap = 5.0f * ui_scale_;
        const ImVec2 label_min(box_min.x, box_min.y - name_size.y - pad * 1.2f);
        const ImVec2 label_max(label_min.x + name_size.x + label_gap + score_size.x + pad * 2.0f,
                               box_min.y - 3.0f * ui_scale_);
        const float label_rounding = (label_max.y - label_min.y) * 0.5f;
        draw->AddRectFilled(label_min, label_max, p.detection_label_bg, label_rounding);
        draw->AddRect(label_min, label_max, IM_COL32(255, 255, 255, 40), label_rounding);
        const float text_y = label_min.y + (label_max.y - label_min.y - name_size.y) * 0.5f;
        draw->AddText(ImVec2(label_min.x + pad, text_y), p.detection_label_text, name.c_str());
        draw->AddText(ImVec2(label_min.x + pad + name_size.x + label_gap, text_y),
                      ImGui::GetColorU32(p.dim), score);
    }
    ImGui::PopFont();
    if (result_.target) {
        const cv::Rect& box = result_.target->bbox;
        const ImVec2 box_min = map(cv::Point2f(box.tl()));
        const ImVec2 box_max = map(cv::Point2f(box.br()));
        for (int i = 3; i >= 1; --i) {
            const float grow = static_cast<float>(i) * 2.0f * ui_scale_;
            draw->AddRect(ImVec2(box_min.x - grow, box_min.y - grow),
                          ImVec2(box_max.x + grow, box_max.y + grow),
                          (p.target & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 30 * (4 - i)),
                          box_rounding + grow, 0, 2.0f * ui_scale_);
        }
        draw->AddRect(box_min, box_max, p.target, box_rounding, 0, 2.5f * ui_scale_);
        const ImVec2 center = map(cv::Point2f(result_.target->center));
        draw->AddLine(reference, center, p.target, 2.0f * ui_scale_);
        draw->AddCircleFilled(center, 5.5f * ui_scale_, IM_COL32_WHITE);
        draw->AddCircleFilled(center, 3.5f * ui_scale_, p.target);
    }
    draw->PopClipRect();
    draw->AddRect(top_left, bottom_right, p.border_strong, rounding);
}
