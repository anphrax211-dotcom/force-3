// Tests for the app's platform-independent core: geometry helpers, the log
// buffer and DetectionSession (model and preset selection, the frame-boundary
// swap, per-frame detection), with the synthetic models in tests/data.
//
// Usage: app_core_test <tests/data folder>

#include "capture_status.hpp"
#include "geometry.hpp"
#include "json_export.hpp"
#include "log_buffer.hpp"
#include "session.hpp"

#include <opencv2/core/persistence.hpp>

#include <spdlog/logger.h>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        ++g_checks;                                                                  \
        if (!(cond)) {                                                               \
            ++g_failures;                                                            \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
        }                                                                            \
    } while (0)

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

bool logged(LogBuffer& buffer, const std::string& part) {
    for (const LogBuffer::Entry& entry : buffer.entries()) {
        if (contains(entry.text, part)) {
            return true;
        }
    }
    return false;
}

bool approx(float a, float b) { return std::fabs(a - b) < 1e-4f; }

// A 640x480 frame: the synthetic models ignore the pixels. Letterboxed into
// their 640x640 input with 80 rows of padding at the top, so a model anchor
// at (x, y) lands at frame (x, y - 80).
const cv::Mat& test_frame() {
    static const cv::Mat frame(480, 640, CV_8UC3, cv::Scalar(30, 30, 30));
    return frame;
}

enum class Outcome { Swapped, Failed, Timeout };

// Runs frames on the current model until the pending switch lands or fails,
// the way the app's loop does. frames: how many ran meanwhile.
Outcome pump(DetectionSession& session, int* frames = nullptr) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    int count = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        if (session.poll()) {
            if (frames) *frames = count;
            return Outcome::Swapped;
        }
        if (!session.pending()) {
            if (frames) *frames = count;
            return Outcome::Failed;
        }
        session.process(test_frame(), cv::Point(320, 240));
        ++count;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return Outcome::Timeout;
}

void test_geometry() {
    std::printf("geometry\n");
    const ScreenRegion region{100, 300, 640, 480};  // top 100, left 300
    CHECK(screen_to_frame({500, 340}, region) == cv::Point(200, 240));
    CHECK(frame_to_screen({200, 240}, region) == cv::Point(500, 340));
    CHECK(screen_to_frame({0, 0}, region) == cv::Point(-300, -100));

    CHECK(effective_max_distance(-1, {640, 480}) == 240);
    CHECK(effective_max_distance(150, {640, 480}) == 150);
    CHECK(effective_max_distance(0, {640, 480}) == 0);

    const cv::Size desktop(1920, 1080);
    CHECK((centered_region({960, 540}, {640, 480}, desktop) == ScreenRegion{300, 640, 640, 480}));
    CHECK((centered_region({100, 100}, {640, 480}, desktop) == ScreenRegion{0, 0, 640, 480}));
    CHECK((centered_region({1900, 1060}, {640, 480}, desktop) ==
           ScreenRegion{600, 1280, 640, 480}));
    CHECK((centered_region({960, 540}, {3000, 2000}, desktop) == ScreenRegion{0, 0, 1920, 1080}));

    PreviewLayout half = fit_preview({640, 480}, {320.0f, 480.0f});
    CHECK(approx(half.scale, 0.5f));
    CHECK(approx(half.size.width, 320.0f) && approx(half.size.height, 240.0f));
    CHECK(approx(half.origin.x, 0.0f) && approx(half.origin.y, 0.0f));
    PreviewLayout capped = fit_preview({640, 480}, {1000.0f, 1000.0f}, 1.0f);
    CHECK(approx(capped.scale, 1.0f));
    CHECK(approx(capped.origin.x, 180.0f));
    const cv::Point2f mapped = capped.to_preview({100.0f, 100.0f});
    CHECK(approx(mapped.x, 280.0f) && approx(mapped.y, 100.0f));
    CHECK(approx(fit_preview({0, 0}, {100.0f, 100.0f}).scale, 0.0f));

    // The app warns when its own window overlaps the capture region.
    const ScreenRegion capture{220, 640, 640, 640};  // centered on 1920x1080
    CHECK(overlaps(capture, ScreenRegion{100, 100, 860, 1400}));
    CHECK(overlaps(capture, ScreenRegion{859, 1279, 10, 10}));   // shares one pixel
    CHECK(!overlaps(capture, ScreenRegion{860, 640, 100, 100}));  // just below
    CHECK(!overlaps(capture, ScreenRegion{220, 1280, 640, 400}));  // just right
    CHECK(!overlaps(capture, ScreenRegion{0, -1500, 1000, 1400}));  // another monitor
    CHECK(!overlaps(capture, ScreenRegion{300, 700, 0, 0}));      // empty
}

void test_stretch() {
    std::printf("stretch and FOV\n");
    const Resolution native{{1920, 1080}, {}, Scaling::stretched};
    const Resolution same{{1920, 1080}, {1920, 1080}, Scaling::stretched};
    const Resolution wide{{1920, 1080}, {1440, 1080}, Scaling::stretched};
    const Resolution bars{{1920, 1080}, {1280, 960}, Scaling::black_bars};
    CHECK(!is_scaled(native) && stretch_of(native).identity());
    CHECK(!is_scaled(same) && stretch_of(same).identity());
    CHECK(is_scaled(wide));
    const Stretch s43 = stretch_of(wide);
    CHECK(std::fabs(s43.x - 4.0 / 3.0) < 1e-12 && s43.y == 1.0);
    // 1280x960 on 1920x1080: 1.5 across, 1.125 down; bars keep the smaller.
    const Stretch even = stretch_of(bars);
    CHECK(even.x == 1.125 && even.y == 1.125);
    CHECK(stretch_of(Resolution{{1920, 1080}, {1280, 960}, Scaling::stretched}) ==
          (Stretch{1.5, 1.125}));

    CHECK(to_screen_size({1440, 1080}, s43) == cv::Size(1920, 1080));
    CHECK(fov_max_radius({1440, 1080}, s43) == 540);
    CHECK(fov_max_radius({1920, 1080}, Stretch{}) == 540);
    // A 300 px circle on the stretched screen is 450 x 600 game pixels.
    const ScreenRegion stretched = fov_region({720, 540}, 300, s43, {1440, 1080});
    CHECK((stretched == ScreenRegion{240, 495, 450, 600}));
    CHECK(fov_radius_of(stretched, s43) == 300);
    // Unscaled: the old default, 640x640 at the center of 1920x1080.
    CHECK((fov_region({960, 540}, 320, Stretch{}, {1920, 1080}) ==
           ScreenRegion{220, 640, 640, 640}));
    CHECK((fov_region({960, 540}, 0, Stretch{}, {1920, 1080}) == ScreenRegion{540, 960, 1, 1}));
    CHECK((fov_region({960, 540}, 2000, Stretch{}, {1920, 1080}) ==
           ScreenRegion{0, 0, 1920, 1080}));
    // Near an edge the region moves to stay on the monitor.
    CHECK((fov_region({100, 540}, 320, Stretch{}, {1920, 1080}) ==
           ScreenRegion{220, 0, 640, 640}));
    CHECK(fov_radius_of(ScreenRegion{0, 0, 640, 480}, Stretch{}) == 240);

    // The target in screen pixels: A is 90 game px across (120 on the
    // stretched screen), B 110 down (110 either way).
    const cv::Point reference(200, 200);
    const std::vector<Detection> detections = {
        {0, 0.9f, cv::Rect(280, 190, 20, 20), cv::Point(290, 200)},
        {1, 0.8f, cv::Rect(190, 300, 20, 20), cv::Point(200, 310)},
    };
    const auto pick = [&](int max_distance, Stretch stretch) {
        const std::optional<Detection> target =
            select_target_on_screen(detections, reference, max_distance, stretch);
        return target ? target->class_id : -1;
    };
    CHECK(pick(200, Stretch{}) == 0);
    CHECK(pick(200, s43) == 1);
    CHECK(pick(115, s43) == 1);
    CHECK(pick(100, s43) == -1);
    CHECK(pick(100, Stretch{}) == 0);
    CHECK(pick(-1, s43) == -1);
    // The detection returned is the unscaled one.
    const std::optional<Detection> target = select_target_on_screen(detections, reference, 200, s43);
    CHECK(target && target->center == cv::Point(200, 310) && target->bbox.x == 190);
    // Equally near: the earlier one, as select_target() decides.
    const std::vector<Detection> tie = {
        {0, 0.9f, cv::Rect(), cv::Point(230, 200)},
        {1, 0.8f, cv::Rect(), cv::Point(170, 200)},
    };
    const std::optional<Detection> first = select_target_on_screen(tie, reference, 100, s43);
    CHECK(first && first->class_id == 0);

    // Resolution settings JSON: written, read back, and errors named.
    for (const Resolution& resolution : {native, wide, bars}) {
        CHECK(resolution_from_json(to_json(resolution)) == resolution);
    }
    CHECK(!contains(to_json(native), "game"));
    const auto error_of = [](const std::string& text) {
        try {
            resolution_from_json(text);
        } catch (const std::runtime_error& e) {
            return std::string(e.what());
        }
        return std::string("no error");
    };
    CHECK(contains(error_of("{ \"screen\": [0, 1080] }"), "\"screen\""));
    CHECK(contains(error_of("{ \"game\": [1440, 1080] }"), "\"screen\""));
    CHECK(contains(error_of("{ \"screen\": [1920, 1080], \"game\": [1440] }"), "\"game\""));
    CHECK(contains(error_of("{ \"screen\": [1920, 1080], \"scaling\": \"fit\" }"),
                   "\"scaling\""));
    CHECK(error_of("not json") != "no error");

    // force-app.json as a whole: the resolution and, once chosen, the device.
    const std::string chosen = to_json(AppSettings{wide, "gpu"});
    CHECK(contains(chosen, ", \"device\": \"gpu\" }"));
    const AppSettings read = settings_from_json(chosen);
    CHECK(read.resolution == wide && read.device == "gpu");
    CHECK(to_json(AppSettings{native, ""}) == to_json(native));
    CHECK(settings_from_json(to_json(native)).device.empty());
    CHECK(settings_from_json(to_json(AppSettings{bars, "cpu"})).device == "cpu");
    const auto settings_error = [](const std::string& text) {
        try {
            settings_from_json(text);
        } catch (const std::runtime_error& e) {
            return std::string(e.what());
        }
        return std::string("no error");
    };
    CHECK(contains(settings_error("{ \"screen\": [1920, 1080], \"device\": \"dml\" }"),
                   "\"device\""));
    CHECK(contains(settings_error("{ \"screen\": [1920, 1080], \"device\": 1 }"), "\"device\""));
    CHECK(contains(settings_error("{ \"device\": \"gpu\" }"), "\"screen\""));
}

void test_capture_status() {
    std::printf("capture status\n");
    using Clock = LogBuffer::Clock;
    const Clock::time_point t0 = Clock::now();
    const auto at = [&](double seconds) {
        return t0 + std::chrono::duration_cast<Clock::duration>(
                        std::chrono::duration<double>(seconds));
    };
    using State = CaptureStatus::State;
    const auto issue_at = [&](double seconds, bool recovered) {
        return std::optional<LogBuffer::CaptureIssue>(
            LogBuffer::CaptureIssue{"ScreenCapture: AcquireNextFrame: DXGI_ERROR_ACCESS_LOST; "
                                    "reinitializing",
                                    at(seconds), recovered});
    };

    CHECK(capture_status(false, t0, at(1), issue_at(2, false), at(3)).state == State::stopped);
    CHECK(capture_status(true, t0, std::nullopt, std::nullopt, at(0.5)).state == State::starting);
    CHECK(capture_status(true, t0, at(4.8), std::nullopt, at(5)).state == State::running);
    CaptureStatus status = capture_status(true, t0, at(2), std::nullopt, at(5));
    CHECK(status.state == State::idle && approx(static_cast<float>(status.seconds), 3.0f));
    CHECK(to_string(status) == "idle for 3 s");

    // A problem after the last frame interrupts the capture...
    status = capture_status(true, t0, at(2), issue_at(3, false), at(5));
    CHECK(status.state == State::interrupted && approx(static_cast<float>(status.seconds), 2.0f));
    CHECK(contains(status.issue, "ACCESS_LOST"));
    CHECK(to_string(status) == "interrupted 2 s ago: " + status.issue);
    // ...also before the first frame...
    CHECK(capture_status(true, t0, std::nullopt, issue_at(1, false), at(5)).state ==
          State::interrupted);
    // ...until a frame arrives or force logs a recovery.
    CHECK(capture_status(true, t0, at(4), issue_at(3, false), at(4.5)).state == State::running);
    CHECK(capture_status(true, t0, at(2), issue_at(3, true), at(5)).state == State::idle);
    // A problem from before this capture started is not this capture's.
    CHECK(capture_status(true, at(1), std::nullopt, issue_at(0.5, false), at(2)).state ==
          State::starting);
}

void test_log_buffer() {
    std::printf("log buffer\n");
    auto buffer = std::make_shared<LogBuffer>(3);
    spdlog::logger logger("test", buffer);
    logger.set_level(spdlog::level::info);
    for (int i = 0; i < 5; ++i) {
        logger.info("message {}", i);
    }
    const std::vector<LogBuffer::Entry> entries = buffer->entries();
    CHECK(entries.size() == 3);
    CHECK(entries.back().text == "message 4");
    CHECK(entries.front().text == "message 2");
    CHECK(entries.back().time.size() == 8);  // HH:MM:SS
    CHECK(buffer->received() == 5);
    CHECK(!buffer->capture_issue());

    logger.warn("OnnxDetector: not a capture problem");
    CHECK(!buffer->capture_issue());
    logger.info("ScreenCapture: region set to 640x480 at (0, 0)");
    CHECK(!buffer->capture_issue());
    logger.warn("ScreenCapture: AcquireNextFrame: DXGI_ERROR_ACCESS_LOST; reinitializing");
    std::optional<LogBuffer::CaptureIssue> issue = buffer->capture_issue();
    CHECK(issue && contains(issue->text, "ACCESS_LOST") && !issue->recovered);
    logger.error("ScreenCapture: IDXGIOutput1::DuplicateOutput failed: E_ACCESSDENIED");
    issue = buffer->capture_issue();
    CHECK(issue && contains(issue->text, "E_ACCESSDENIED") && !issue->recovered);
    logger.info("ScreenCapture: region set to 640x480 at (0, 0)");
    CHECK(!buffer->capture_issue()->recovered);
    logger.info("ScreenCapture: Desktop Duplication recovered");
    issue = buffer->capture_issue();
    CHECK(issue && issue->recovered && contains(issue->text, "E_ACCESSDENIED"));
}

void test_session(const std::filesystem::path& data, LogBuffer& log) {
    std::printf("session\n");
    const std::vector<ModelEntry> models = load_models((data / "models.json").string());
    const std::vector<Preset> presets =
        load_presets((data / "presets.json").string(), models);
    DetectionSession session(models, presets);
    const cv::Mat& frame = test_frame();

    // No model yet: preview only.
    CHECK(!session.process(frame, {320, 240}).ran);
    CHECK(!session.active_fields());
    CHECK(session.describe() == "no model");

    // A model, built on the worker and swapped in at a frame boundary.
    session.select_model("game_a");
    CHECK(session.pending() && session.pending()->what == "model 'game_a'");
    CHECK(pump(session) == Outcome::Swapped);
    CHECK(session.active() && session.active()->entry.id == "game_a");
    CHECK(session.model_generation() == 1);
    CHECK(!session.preset() && session.classes().all());
    CHECK(!session.pending());
    FrameResult result = session.process(frame, {320, 240});
    CHECK(result.ran && result.detections.size() == 3);
    // All three are 120 px from (320, 240): the most confident wins the tie.
    CHECK(result.target && result.target->center == cv::Point(200, 240));
    CHECK(result.max_distance == 240);
    std::optional<ActiveFields> fields = session.active_fields();
    CHECK(fields && fields->id == "game_a" && fields->name == "Game A");
    CHECK(fields && fields->input == "640");
    CHECK(fields && fields->provider == "CPUExecutionProvider (requested cpu)");
    CHECK(fields && fields->class_count == 2 && fields->names_source == "metadata");
    CHECK(fields && fields->preset == "none" && fields->targets == "all");
    CHECK(fields && fields->thresholds == "conf 0.25, iou 0.45, max_distance auto");
    CHECK(logged(log, "active model [model 'game_a']: 'game_a' (\"Game A\""));
    CHECK(logged(log, "| previous none"));

    // The reference point must be in frame coordinates. With the region at
    // (left 300, top 100), screen point (500, 340) is frame point (200, 240).
    const ScreenRegion region{100, 300, 640, 480};
    result = session.process(frame, screen_to_frame({500, 340}, region));
    CHECK(result.target && result.target->center == cv::Point(200, 240));
    // Passing the screen point unconverted picks another detection.
    result = session.process(frame, {500, 340});
    CHECK(result.target && result.target->center == cv::Point(440, 240));

    // Tuning edits make a result stale.
    result = session.process(frame, {320, 240});
    CHECK(session.is_current(result));
    session.tuning().conf = 0.5f;
    CHECK(!session.is_current(result));
    result = session.process(frame, {320, 240});
    CHECK(session.is_current(result) && result.detections.size() == 3);
    session.tuning().conf = 0.25f;

    // A preset for the running model applies at once, with no build.
    session.select_preset("a-squares");
    CHECK(!session.pending());
    CHECK(session.preset() && session.preset()->name == "a-squares");
    CHECK(session.classes().ids() == std::vector<int>{1});
    CHECK(approx(session.tuning().conf, 0.3f) && approx(session.tuning().iou, 0.5f));
    CHECK(session.tuning().max_distance == 150);
    CHECK(session.model_generation() == 1);
    CHECK(!session.is_current(result));
    std::optional<ScreenRegion> requested = session.take_region_request();
    CHECK((requested && *requested == ScreenRegion{10, 20, 640, 480}));
    CHECK(!session.take_region_request());
    result = session.process(frame, {320, 240});
    CHECK(result.detections.size() == 2);
    for (const Detection& detection : result.detections) {
        CHECK(detection.class_id == 1);
    }
    // (440, 240) at 0.55 and (320, 120) at 0.80 tie at 120 px.
    CHECK(result.target && result.target->center == cv::Point(320, 120));
    CHECK(result.max_distance == 150);
    CHECK(logged(log, "active model [preset 'a-squares']"));

    // A preset for another model: the current model keeps running until the
    // new one is built, then both change together.
    session.select_preset("b-green");
    CHECK(session.pending() && session.pending()->what == "preset 'b-green' (model 'game_b')");
    CHECK(session.active()->entry.id == "game_a" && session.preset()->name == "a-squares");
    int frames_on_old_model = -1;
    CHECK(pump(session, &frames_on_old_model) == Outcome::Swapped);
    std::printf("  frames run on game_a while game_b was building: %d\n", frames_on_old_model);
    CHECK(session.active()->entry.id == "game_b");
    CHECK(session.preset() && session.preset()->name == "b-green");
    CHECK(session.classes().ids() == std::vector<int>{1});
    CHECK(session.model_generation() == 2);
    CHECK(approx(session.tuning().conf, 0.3f));  // b-green has no conf: kept
    fields = session.active_fields();
    CHECK(fields && fields->targets == "green (1)" && fields->names_source == "given");
    CHECK(fields && fields->class_count == 3);
    result = session.process(frame, {320, 240});
    CHECK(result.detections.size() == 1);
    CHECK(!result.detections.empty() && result.detections[0].class_id == 1 &&
          result.detections[0].center == cv::Point(100, 220));
    CHECK(session.active()->detector->class_names()[1] == "green");
    CHECK(logged(log, "active model [preset 'b-green' (model 'game_b')]"));
    CHECK(logged(log, "| previous 'game_a'"));

    // A failed build keeps the current model and preset, and reports why.
    session.select_model("broken");
    CHECK(pump(session) == Outcome::Failed);
    CHECK(contains(session.last_error(), "has no class scores"));
    CHECK(contains(session.last_error(), "still running 'game_b'"));
    CHECK(session.active()->entry.id == "game_b" && session.preset()->name == "b-green");
    CHECK(session.model_generation() == 2);

    // An unknown target class, for the running model: no change.
    session.select_preset("b-purple");
    CHECK(!session.pending());
    CHECK(contains(session.last_error(), "purple") &&
          contains(session.last_error(), "keeping preset 'b-green'"));
    CHECK(session.preset()->name == "b-green");

    // An out-of-range class id, for another model: the build is discarded.
    session.select_preset("a-badid");
    CHECK(session.last_error().empty());  // a new selection clears the old error
    CHECK(pump(session) == Outcome::Failed);
    CHECK(contains(session.last_error(), "class id 7"));
    CHECK(session.active()->entry.id == "game_b");

    // Latest wins: a preset for the running model drops a pending build.
    session.select_model("game_a");
    CHECK(session.pending());
    session.select_preset("b-green");
    CHECK(!session.pending());
    CHECK(logged(log, "preset 'b-green' replaces the pending model 'game_a'"));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    for (int i = 0; i < 50; ++i) {
        CHECK(!session.poll());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(session.active()->entry.id == "game_b" && session.model_generation() == 2);

    // Latest wins: of two builds, the second lands.
    session.select_model("game_a");
    session.select_preset("a-squares");
    CHECK(session.pending() && session.pending()->what == "preset 'a-squares' (model 'game_a')");
    CHECK(pump(session) == Outcome::Swapped);
    CHECK(session.active()->entry.id == "game_a");
    CHECK(session.preset() && session.preset()->name == "a-squares");
    CHECK(session.take_region_request().has_value());

    // Selecting the running model drops its preset at once.
    result = session.process(frame, {320, 240});
    session.select_model("game_a");
    CHECK(!session.pending());
    CHECK(!session.preset() && session.classes().all());
    CHECK(!session.is_current(result));
    CHECK(session.model_generation() == 3);
    CHECK(session.process(frame, {320, 240}).detections.size() == 3);

    // Target classes set live: the preset stays, and reads as modified.
    session.select_preset("a-squares");  // game_a is running: applied at once
    CHECK(session.take_region_request().has_value());
    CHECK(session.preset() && !session.preset_modified());
    result = session.process(frame, {320, 240});
    session.set_target_classes(ClassFilter({0}));
    CHECK(!session.is_current(result));
    CHECK(session.preset_modified() && session.preset()->name == "a-squares");
    CHECK(logged(log, "targets: circle (0)"));
    // Anchor 1 scores class 0 at 0.60 and class 1 at 0.55: a circle now.
    result = session.process(frame, {320, 240});
    CHECK(result.detections.size() == 2);
    for (const Detection& detection : result.detections) {
        CHECK(detection.class_id == 0);
    }
    session.set_target_classes(ClassFilter({1}));  // back to the preset's
    CHECK(!session.preset_modified());
    session.tuning().iou = 0.6f;
    CHECK(session.preset_modified());
    session.tuning().iou = 0.5f;
    CHECK(!session.preset_modified());
    session.set_target_classes(ClassFilter());
    CHECK(session.classes().all() && session.preset_modified());
    CHECK(session.process(frame, {320, 240}).detections.size() == 3);
    session.select_model("game_a");  // drops the preset
    CHECK(!session.preset() && !session.preset_modified() && session.classes().all());

    // A reloaded registry: the running model and its state stay.
    session.replace_registry(models, std::vector<Preset>(presets.begin(), presets.begin() + 1));
    CHECK(session.presets().size() == 1 && session.active()->entry.id == "game_a");
    CHECK(logged(log, "registry: 3 models, 1 presets"));
    session.select_preset("a-squares");
    CHECK(contains(session.last_error(), "no preset 'a-squares'"));
    session.replace_registry(models, presets);
    session.clear_error();

    CHECK(!session.process(cv::Mat(), {0, 0}).ran);

    // Unknown names.
    session.select_model("nope");
    CHECK(contains(session.last_error(), "no model 'nope'"));
    session.select_preset("nope");
    CHECK(contains(session.last_error(), "no preset 'nope'"));
    session.clear_error();
    CHECK(session.last_error().empty());

    // Destroyed while a build is running: joins the worker.
    session.select_model("game_b");
}

// A temporary folder, removed when the test ends.
struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device random;
        path = std::filesystem::temp_directory_path() /
               ("force_app_test_" + std::to_string(random()));
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

void write_file(const std::filesystem::path& path, const std::string& text) {
    std::ofstream(path, std::ios::binary) << text;
}

// Where models run: force-2's "dml" device, and DetectionSession::set_device()
// rebuilding the running model on another device.
void test_device(const std::filesystem::path& data, LogBuffer& log) {
    std::printf("device\n");
    CHECK(OnnxDetector::device_available("cpu"));
    CHECK(!OnnxDetector::device_available("gpu"));
    CHECK(!OnnxDetector::device_available(""));
    const bool dml = OnnxDetector::device_available("dml");
    std::printf("  this ONNX Runtime build %s DirectML\n", dml ? "has" : "does not have");

    // "dml" runs on DirectML where the build has it and a GPU starts; anywhere
    // else on the CPU, with a warning that says why.
    {
        OnnxDetector detector((data / "model_a.onnx").string(), 0.25f, 0.45f, 640, "dml");
        const std::string provider = detector.provider();
        std::printf("  \"dml\" ran on %s\n", provider.c_str());
        CHECK(provider == "CPUExecutionProvider" ||
              (dml && provider == "DmlExecutionProvider"));
        if (!dml) {
            CHECK(logged(log, "device \"dml\" requested, but this ONNX Runtime build has no "
                              "DmlExecutionProvider; using the CPU"));
        } else if (provider == "CPUExecutionProvider") {
            CHECK(logged(log, "could not use DmlExecutionProvider ("));
        }
        CHECK(detector.infer(test_frame()).size() == 3);
    }
    bool threw = false;
    try {
        OnnxDetector detector((data / "model_a.onnx").string(), 0.25f, 0.45f, 640, "gpu");
    } catch (const std::invalid_argument& e) {
        threw = contains(e.what(), "\"cuda\", \"dml\" or \"cpu\"");
    }
    CHECK(threw);

    // models.json takes "dml" too.
    const std::filesystem::path registry =
        std::filesystem::temp_directory_path() / "force-app-test-models.json";
    {
        std::ofstream out(registry);
        out << "{ \"models\": [ { \"id\": \"m\", \"path\": \""
            << std::filesystem::absolute(data / "model_a.onnx").generic_string()
            << "\", \"device\": \"dml\" } ] }\n";
    }
    const std::vector<ModelEntry> dml_models = load_models(registry.string());
    CHECK(dml_models.size() == 1 && dml_models[0].device == "dml");
    std::filesystem::remove(registry);

    const std::vector<ModelEntry> models = load_models((data / "models.json").string());
    const std::vector<Preset> presets =
        load_presets((data / "presets.json").string(), models);
    DetectionSession session(models, presets);
    CHECK(!session.device());
    // Nothing running: nothing to build.
    session.set_device(std::string("cpu"));
    CHECK(session.device() && *session.device() == "cpu" && !session.pending());

    session.select_preset("a-squares");
    CHECK(pump(session) == Outcome::Swapped);
    CHECK(session.active()->entry.device == "cpu");
    session.tuning().conf = 0.33f;  // an edit after the preset
    const std::vector<int> classes = session.classes().ids();
    const std::uint64_t generation = session.model_generation();

    // The same device again: nothing to build.
    session.set_device(std::string("cpu"));
    CHECK(!session.pending());

    // Another device: the running model is built again on it, and keeps
    // running meanwhile; its preset, classes and tuning stay.
    session.set_device(std::string("dml"));
    CHECK(session.pending() && session.pending()->device_rebuild);
    CHECK(session.pending() && session.pending()->what == "model 'game_a' on DirectML");
    CHECK(logged(log, "building model 'game_a' on DirectML on the worker thread (dml)"));
    CHECK(session.active()->entry.device == "cpu");
    CHECK(session.process(test_frame(), {320, 240}).ran);
    CHECK(pump(session) == Outcome::Swapped);
    CHECK(session.active()->entry.device == "dml");
    CHECK(session.model_generation() == generation + 1);
    CHECK(session.preset() && session.preset()->name == "a-squares");
    CHECK(approx(session.tuning().conf, 0.33f));
    CHECK(session.classes().ids() == classes);
    CHECK(session.preset_modified());
    std::optional<ActiveFields> fields = session.active_fields();
    CHECK(fields && contains(fields->provider, "(requested dml)"));
    CHECK(session.process(test_frame(), {320, 240}).ran);

    // A selection for the running model during the rebuild applies at once,
    // and the rebuild stays: what was applied carries over.
    session.set_device(std::string("cpu"));
    CHECK(session.pending() && session.pending()->device_rebuild);
    session.select_model("game_a");  // drops the preset now
    CHECK(!session.preset() && session.classes().all());
    CHECK(session.pending() && session.pending()->device_rebuild);
    CHECK(pump(session) == Outcome::Swapped);
    CHECK(session.active()->entry.device == "cpu");
    CHECK(!session.preset() && session.classes().all());

    // Back to the running model's device before the rebuild lands: cancelled.
    session.set_device(std::string("dml"));
    CHECK(session.pending());
    session.set_device(std::string("cpu"));
    CHECK(!session.pending());
    CHECK(logged(log, "device the CPU cancels the pending model 'game_a' on DirectML"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!session.poll());
    CHECK(session.active()->entry.device == "cpu");

    // A switch pending to another model is built again on the new device.
    session.select_model("game_b");
    CHECK(session.pending() && !session.pending()->device_rebuild);
    session.set_device(std::string("dml"));
    CHECK(session.pending() && session.pending()->what == "model 'game_b'");
    CHECK(pump(session) == Outcome::Swapped);
    CHECK(session.active()->entry.id == "game_b" && session.active()->entry.device == "dml");

    // nullopt: models.json's device again.
    session.set_device(std::nullopt);
    CHECK(session.pending() &&
          session.pending()->what == "model 'game_b' on models.json's device");
    CHECK(pump(session) == Outcome::Swapped);
    CHECK(session.active()->entry.id == "game_b" && session.active()->entry.device == "cpu");
}

void test_json_export(const std::filesystem::path& data, LogBuffer& log) {
    std::printf("json export\n");
    (void)log;
    CHECK(json_quote("plain") == "\"plain\"");
    CHECK(json_quote("a\"b\\c\nd\te") == "\"a\\\"b\\\\c\\nd\\te\"");
    CHECK(json_quote(std::string("x\x01y")) == "\"xy\"");  // no short escape: dropped
    CHECK(json_quote("caf\xC3\xA9") == "\"caf\xC3\xA9\"");  // UTF-8 stays raw

    const std::vector<std::string> names = {"circle", "square"};
    Preset preset = make_preset("a-custom", "game_a", Tuning{0.35f, 0.5f, 120}, ClassFilter({1}),
                                names, true, ScreenRegion{10, 20, 640, 480});
    CHECK(preset.target_classes && preset.target_classes->size() == 1 &&
          (*preset.target_classes)[0].name == "square");
    CHECK(to_json(preset) ==
          "{ \"name\": \"a-custom\", \"model_id\": \"game_a\", \"target_classes\": "
          "[\"square\"], \"conf\": 0.35, \"iou\": 0.5, \"max_distance\": 120, \"region\": "
          "{ \"top\": 10, \"left\": 20, \"width\": 640, \"height\": 480 } }");
    // By id: when asked, or when a name is missing or not unique.
    Preset by_id = make_preset("a-ids", "game_a", Tuning{}, ClassFilter({0, 1}), names, false,
                               std::nullopt);
    CHECK(by_id.target_classes && (*by_id.target_classes)[0].id == 0 &&
          (*by_id.target_classes)[0].name.empty());
    Preset duplicate = make_preset("d", "game_a", Tuning{}, ClassFilter({0}), {"x", "x"}, true,
                                   std::nullopt);
    CHECK(duplicate.target_classes && (*duplicate.target_classes)[0].id == 0);
    Preset all = make_preset("b \"quoted\" caf\xC3\xA9", "game_b", Tuning{}, ClassFilter(), {},
                             true, std::nullopt);
    CHECK(!all.target_classes && !all.region && all.max_distance == -1);

    // What to_json() writes loads back through force-2's preset loader, and
    // applies.
    TempDir temp;
    const std::vector<ModelEntry> models = load_models((data / "models.json").string());
    write_file(temp.path / "presets.json", "{ \"presets\": [\n  " + to_json(preset) + ",\n  " +
                                                to_json(by_id) + ",\n  " + to_json(all) +
                                                "\n] }\n");
    std::vector<Preset> loaded;
    try {
        loaded = load_presets((temp.path / "presets.json").string(), models);
    } catch (const std::exception& e) {
        std::printf("  load_presets: %s\n", e.what());
    }
    CHECK(loaded.size() == 3);
    if (loaded.size() == 3) {
        const Preset& custom = loaded[0];
        CHECK(custom.name == "a-custom" && custom.model_id == "game_a");
        CHECK(custom.target_classes && custom.target_classes->size() == 1 &&
              (*custom.target_classes)[0].name == "square");
        CHECK(custom.conf && approx(*custom.conf, 0.35f) && custom.iou && approx(*custom.iou, 0.5f));
        CHECK(custom.max_distance == 120);
        CHECK(custom.region && custom.region->top == 10 && custom.region->left == 20 &&
              custom.region->width == 640 && custom.region->height == 480);
        CHECK(loaded[1].target_classes && loaded[1].target_classes->size() == 2 &&
              (*loaded[1].target_classes)[1].id == 1);
        CHECK(loaded[2].name == all.name && !loaded[2].target_classes && !loaded[2].region);
        CHECK(loaded[2].max_distance == -1);
    }

    DetectionSession session(models, loaded);
    session.select_model("game_a");
    CHECK(pump(session) == Outcome::Swapped);
    session.select_preset("a-custom");
    CHECK(session.preset() && session.classes().ids() == std::vector<int>{1});
    CHECK(approx(session.tuning().conf, 0.35f) && session.tuning().max_distance == 120);

    // A snapshot's JSON: valid, and every detection with its class name.
    const FrameResult result = session.process(test_frame(), {320, 240});
    CHECK(result.ran && result.detections.size() == 2 && result.target);
    SnapshotInfo info;
    info.time = "2026-12-20 10:00:00";
    info.image = "snapshot.png";
    info.region = ScreenRegion{100, 300, 640, 480};
    info.reference_screen = {620, 340};
    info.model_id = "game_a";
    info.model_path = "C:\\models\\model_a.onnx";
    info.preset = session.preset()->name;
    info.tuning = session.tuning();
    info.class_names = session.active()->detector->class_names();
    const std::string json = snapshot_json(info, result);
    write_file(temp.path / "snapshot.json", json);
    try {
        cv::FileStorage file((temp.path / "snapshot.json").string(),
                             cv::FileStorage::READ | cv::FileStorage::FORMAT_JSON);
        CHECK(file.isOpened());
        CHECK(static_cast<std::string>(file["model"]["path"]) == info.model_path);
        CHECK(static_cast<std::string>(file["preset"]) == "a-custom");
        CHECK(static_cast<int>(file["region"]["left"]) == 300);
        CHECK(static_cast<int>(file["radius"]) == 120);
        CHECK(static_cast<double>(file["stretch"]["x"]) == 1.0 &&
              static_cast<double>(file["stretch"]["y"]) == 1.0);
        const cv::FileNode detections = file["detections"];
        CHECK(detections.isSeq() && detections.size() == 2);
        if (detections.size() == 2) {
            CHECK(static_cast<std::string>(detections[0]["class"]) == "square");
            CHECK(static_cast<int>(detections[0]["box"][2]) > 0);
            const cv::FileNode center = detections[0]["center"];
            const cv::FileNode screen = detections[0]["center_screen"];
            CHECK(static_cast<int>(screen[0]) == static_cast<int>(center[0]) + 300);
            CHECK(static_cast<int>(screen[1]) == static_cast<int>(center[1]) + 100);
        }
        CHECK(static_cast<int>(file["target"]["center"][1]) == result.target->center.y);
    } catch (const cv::Exception& e) {
        std::printf("  cv::FileStorage: %s\n", e.what());
        CHECK(false);
    }
    // A stretched frame: the automatic radius is half the shorter side of
    // the frame as the screen shows it, here 640x240.
    const int max_distance = session.tuning().max_distance;
    session.tuning().max_distance = -1;
    const FrameResult squeezed = session.process(test_frame(), {320, 240}, Stretch{1.0, 0.5});
    CHECK(squeezed.ran && squeezed.max_distance == 120 && squeezed.stretch == (Stretch{1.0, 0.5}));
    session.tuning().max_distance = max_distance;

    // No model, no target: those keys are left out rather than null.
    FrameResult empty;
    SnapshotInfo bare;
    const std::string bare_json = snapshot_json(bare, empty);
    CHECK(!contains(bare_json, "null") && !contains(bare_json, "\"model\"") &&
          !contains(bare_json, "\"target\"") && contains(bare_json, "\"detections\": []"));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <tests/data folder>\n", argv[0]);
        return 2;
    }
    auto log = std::make_shared<LogBuffer>(1000);
    spdlog::default_logger()->sinks().push_back(log);

    try {
        test_geometry();
        test_stretch();
        test_log_buffer();
        test_capture_status();
        test_session(argv[1], *log);
        test_device(argv[1], *log);
        test_json_export(argv[1], *log);
    } catch (const std::exception& e) {
        std::printf("FAIL: exception: %s\n", e.what());
        ++g_failures;
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
