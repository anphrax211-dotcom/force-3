// Tests for the app's platform-independent core: geometry helpers, the log
// buffer and DetectionSession (model and preset selection, the frame-boundary
// swap, per-frame detection), with the synthetic models in tests/data.
//
// Usage: app_core_test <tests/data folder>

#include "geometry.hpp"
#include "log_buffer.hpp"
#include "session.hpp"

#include <spdlog/logger.h>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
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
        test_log_buffer();
        test_session(argv[1], *log);
    } catch (const std::exception& e) {
        std::printf("FAIL: exception: %s\n", e.what());
        ++g_failures;
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
