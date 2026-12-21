// ui_shot: renders force-app's window to a PNG on Linux, to look at the UI
// without a Windows machine. It runs the app's own App class, theme and
// DetectionSession, with ImGui's OpenGL 3 backend in an X11 window (use
// xvfb-run when there is no display). Only the platform differs: the
// "captured screen" is a still image, so the capture numbers in the status
// line describe that stand-in, not Desktop Duplication.
//
//   xvfb-run -s "-screen 0 2560x1600x24" ./ui_shot --models tests/data/models.json
//       --presets tests/data/presets.json --preset a-squares --capture --out shot.png
//   (one command line)

#include "app.hpp"
#include "log_buffer.hpp"
#include "platform.hpp"
#include "session.hpp"
#include "theme.hpp"

#include "model_registry.hpp"

#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <spdlog/spdlog.h>

#include <GL/gl.h>
#include <GL/glx.h>
#include <X11/Xlib.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

struct Options {
    std::string models = "models.json";
    std::string presets = "presets.json";
    std::string model;
    std::string preset;
    std::string image;  // the stand-in screen; a drawn one when empty
    std::string out = "ui_shot.png";
    std::string fonts = FORCE_APP_FONTS_DIR;  // assets/fonts
    int width = 1400;
    int height = 860;
    float scale = 1.0f;
    bool capture = false;
    double seconds = 1.5;  // to run after the model is loaded
    cv::Size game;         // a stretched game's resolution; empty: none
    bool bars = false;     // black bars rather than stretched
    int fov = -2;          // FOV radius; -2: the app's default
    std::string device;    // "cpu" or "gpu"; empty: the app's default
    // A mouse drag once the model is loaded: press at (x, y), move dy, release.
    std::optional<cv::Point3i> drag;
};

void usage() {
    std::printf(
        "Usage: ui_shot [options]\n"
        "  --models <file>     model registry (default models.json)\n"
        "  --presets <file>    presets (default presets.json)\n"
        "  --model <id> | --preset <name>   select at startup\n"
        "  --capture           start the (stand-in) capture\n"
        "  --image <png>       the stand-in screen (default: a drawn one, 1920x1080)\n"
        "  --size <w>x<h>      window size at scale 1 (default 1400x860)\n"
        "  --scale <s>         UI scale, as for a DPI of 96*s (default 1)\n"
        "  --seconds <s>       run this long after the model loads (default 1.5)\n"
        "  --game <w>x<h>      a game at this resolution, stretched to the screen: the\n"
        "                      stand-in screen is scaled to it, as the desktop is in game\n"
        "  --bars              with --game: black bars rather than stretched\n"
        "  --fov <px>          FOV radius in screen pixels (-1: the largest)\n"
        "  --device <name>     cpu or gpu (default: gpu if the ONNX Runtime build has one)\n"
        "  --drag <x>,<y>,<dy> once loaded, press the mouse at window point (x, y) (scale\n"
        "                      1), move it dy down (negative: up) over 10 frames, release\n"
        "  --fonts <dir>       Inter and Anton (default: the source tree's assets/fonts)\n"
        "  --out <png>         output (default ui_shot.png)\n");
}

bool parse(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            usage();
            std::exit(0);
        }
        if (arg == "--capture") {
            options.capture = true;
            continue;
        }
        if (arg == "--bars") {
            options.bars = true;
            continue;
        }
        if (i + 1 >= argc) {
            return false;
        }
        const std::string value = argv[++i];
        if (arg == "--models") {
            options.models = value;
        } else if (arg == "--presets") {
            options.presets = value;
        } else if (arg == "--model") {
            options.model = value;
        } else if (arg == "--preset") {
            options.preset = value;
        } else if (arg == "--image") {
            options.image = value;
        } else if (arg == "--out") {
            options.out = value;
        } else if (arg == "--fonts") {
            options.fonts = value;
        } else if (arg == "--size") {
            if (std::sscanf(value.c_str(), "%dx%d", &options.width, &options.height) != 2 ||
                options.width <= 0 || options.height <= 0) {
                return false;
            }
        } else if (arg == "--scale") {
            options.scale = std::strtof(value.c_str(), nullptr);
            if (!(options.scale > 0.0f)) {
                return false;
            }
        } else if (arg == "--seconds") {
            options.seconds = std::strtod(value.c_str(), nullptr);
        } else if (arg == "--game") {
            if (std::sscanf(value.c_str(), "%dx%d", &options.game.width, &options.game.height) !=
                    2 ||
                options.game.width <= 0 || options.game.height <= 0) {
                return false;
            }
        } else if (arg == "--drag") {
            cv::Point3i drag;
            if (std::sscanf(value.c_str(), "%d,%d,%d", &drag.x, &drag.y, &drag.z) != 3) {
                return false;
            }
            options.drag = drag;
        } else if (arg == "--fov") {
            options.fov = std::atoi(value.c_str());
            if (options.fov < -1) {
                return false;
            }
        } else if (arg == "--device") {
            if (value != "cpu" && value != "gpu") {
                return false;
            }
            options.device = value;
        } else {
            return false;
        }
    }
    return true;
}

// A stand-in screen: a dark scene with a few shapes. Shapes under the
// detections are added once the model has run (see main()).
cv::Mat drawn_screen() {
    cv::Mat screen(1080, 1920, CV_8UC3);
    for (int y = 0; y < screen.rows; ++y) {
        const double t = static_cast<double>(y) / screen.rows;
        screen.row(y).setTo(cv::Scalar(70 - 40 * t, 52 - 30 * t, 40 - 24 * t));
    }
    cv::rectangle(screen, cv::Rect(0, 760, 1920, 320), cv::Scalar(34, 40, 30), cv::FILLED);
    for (int x = 0; x < 1920; x += 120) {
        cv::line(screen, cv::Point(x, 760), cv::Point(960 + (x - 960) * 3, 1080),
                 cv::Scalar(46, 54, 42), 1, cv::LINE_AA);
    }
    return screen;
}

// The capture: the region's part of the still screen, at about 60 frames/s.
// `current` follows the region, for main().
class StillCapture final : public FrameSource {
public:
    StillCapture(const cv::Mat& screen, const ScreenRegion& region, ScreenRegion& current)
        : screen_(screen), current_(current) {
        set_region(region);
    }

    bool grab(cv::Mat& frame) override {
        const Clock::time_point start = Clock::now();
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        const Clock::time_point copy_start = Clock::now();
        screen_(cv::Rect(region_.left, region_.top, region_.width, region_.height))
            .copyTo(frame);
        const Clock::time_point end = Clock::now();
        wait_ms_ = std::chrono::duration<double, std::milli>(copy_start - start).count();
        copy_ms_ = std::chrono::duration<double, std::milli>(end - copy_start).count();
        return true;
    }
    ScreenRegion region() const override { return region_; }
    void set_region(const ScreenRegion& region) override {
        if (region.left < 0 || region.top < 0 || region.width <= 0 || region.height <= 0 ||
            region.left + region.width > screen_.cols ||
            region.top + region.height > screen_.rows) {
            throw std::invalid_argument("region outside the screen");
        }
        region_ = region;
        current_ = region;
    }
    cv::Size desktop_size() const override { return screen_.size(); }
    double avg_wait_ms() const override { return wait_ms_; }
    double avg_copy_ms() const override { return copy_ms_; }

private:
    const cv::Mat& screen_;
    ScreenRegion& current_;
    ScreenRegion region_;
    double wait_ms_ = 0.0;
    double copy_ms_ = 0.0;
};

class ShotPlatform final : public Platform {
public:
    explicit ShotPlatform(cv::Mat screen) : screen_(std::move(screen)) {}
    ~ShotPlatform() override {
        if (texture_ != 0) {
            glDeleteTextures(1, &texture_);
        }
    }

    cv::Mat& screen() { return screen_; }
    // The region of the last capture started; nothing before the first.
    const std::optional<ScreenRegion>& captured_region() const { return captured_region_; }

    std::unique_ptr<FrameSource> start_capture(const ScreenRegion& region,
                                               unsigned /*timeout_ms*/) override {
        captured_region_ = ScreenRegion{};
        return std::make_unique<StillCapture>(screen_, region, *captured_region_);
    }
    cv::Size desktop_size() const override { return screen_.size(); }
    // On a second monitor, right of the primary one: no overlap warning.
    std::optional<ScreenRegion> window_rect() const override {
        return ScreenRegion{100, screen_.cols + 100, 1400, 860};
    }
    bool upload_preview(const cv::Mat& frame) override {
        cv::Mat rgba;
        cv::cvtColor(frame, rgba, frame.channels() == 4 ? cv::COLOR_BGRA2RGBA
                                                        : cv::COLOR_BGR2RGBA);
        if (texture_ == 0) {
            glGenTextures(1, &texture_);
        }
        glBindTexture(GL_TEXTURE_2D, texture_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, rgba.cols, rgba.rows, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, rgba.data);
        return glGetError() == GL_NO_ERROR;
    }
    ImTextureID preview_texture() const override {
        return static_cast<ImTextureID>(texture_);
    }

private:
    cv::Mat screen_;
    std::optional<ScreenRegion> captured_region_;
    GLuint texture_ = 0;
};

// An X11 window with a GLX context, current on this thread.
struct GlWindow {
    Display* display = nullptr;
    Window window = 0;
    GLXContext context = nullptr;

    bool create(int width, int height) {
        display = XOpenDisplay(nullptr);
        if (!display) {
            std::fprintf(stderr, "error: no X display (run under xvfb-run)\n");
            return false;
        }
        int attributes[] = {GLX_RGBA, GLX_DOUBLEBUFFER, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8,
                            GLX_BLUE_SIZE, 8, GLX_ALPHA_SIZE, 8, None};
        XVisualInfo* visual = glXChooseVisual(display, DefaultScreen(display), attributes);
        if (!visual) {
            std::fprintf(stderr, "error: no RGBA double-buffered GLX visual\n");
            return false;
        }
        const Window root = RootWindow(display, visual->screen);
        XSetWindowAttributes window_attributes{};
        window_attributes.colormap = XCreateColormap(display, root, visual->visual, AllocNone);
        window_attributes.event_mask = StructureNotifyMask;
        window = XCreateWindow(display, root, 0, 0, static_cast<unsigned>(width),
                               static_cast<unsigned>(height), 0, visual->depth, InputOutput,
                               visual->visual, CWColormap | CWEventMask, &window_attributes);
        context = glXCreateContext(display, visual, nullptr, True);
        XFree(visual);
        if (!context) {
            std::fprintf(stderr, "error: glXCreateContext failed\n");
            return false;
        }
        XMapWindow(display, window);
        XEvent event;
        do {
            XNextEvent(display, &event);
        } while (event.type != MapNotify);
        glXMakeCurrent(display, window, context);
        return true;
    }

    ~GlWindow() {
        if (display) {
            glXMakeCurrent(display, None, nullptr);
            if (context) {
                glXDestroyContext(display, context);
            }
            if (window) {
                XDestroyWindow(display, window);
            }
            XCloseDisplay(display);
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse(argc, argv, options)) {
        usage();
        return 2;
    }
    const int width = static_cast<int>(options.width * options.scale);
    const int height = static_cast<int>(options.height * options.scale);

    auto log = std::make_shared<LogBuffer>(500);
    spdlog::default_logger()->sinks().push_back(log);

    std::vector<ModelEntry> models;
    std::vector<Preset> presets;
    std::string registry_error;
    try {
        models = load_models(options.models);
        presets = load_presets(options.presets, models);
    } catch (const std::exception& e) {
        registry_error = e.what();
        spdlog::error("{}", registry_error);
    }

    cv::Mat screen = options.image.empty() ? drawn_screen() : cv::imread(options.image);
    if (screen.empty()) {
        std::fprintf(stderr, "error: cannot read %s\n", options.image.c_str());
        return 1;
    }
    // In a stretched game the desktop, so the capture, is the game's size.
    Resolution resolution;
    if (options.game.width > 0) {
        resolution = Resolution{screen.size(), options.game,
                                options.bars ? Scaling::black_bars : Scaling::stretched};
        cv::resize(screen, screen, options.game, 0.0, 0.0, cv::INTER_AREA);
    }

    GlWindow gl;
    if (!gl.create(width, height)) {
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    spdlog::info("{}", load_fonts(bundled_fonts(options.fonts)));
    apply_theme(options.scale);
    ImGui_ImplOpenGL3_Init();

    int exit_code = 0;
    {
        ShotPlatform platform(std::move(screen));
        DetectionSession session(std::move(models), std::move(presets));
        App app(session, *log, platform, options.scale,
                RegistryFiles{options.models, options.presets, true}, registry_error);
        // As force_app does: the device first, so the first build uses it.
        if (!options.device.empty()) {
            app.set_device_choice(options.device, false);
        }
        if (!options.preset.empty()) {
            session.select_preset(options.preset);
        } else if (!options.model.empty()) {
            session.select_model(options.model);
        }
        if (options.game.width > 0) {
            app.set_resolution(resolution);
        }
        if (options.fov != -2) {
            session.tuning().max_distance = options.fov;
        }
        if (options.capture) {
            app.start_capture();
        }

        const bool wanted_model = !options.preset.empty() || !options.model.empty();
        bool painted = !options.image.empty();
        const Clock::time_point started = Clock::now();
        std::optional<Clock::time_point> loaded;
        int drag_frame = 0;
        cv::Mat pixels(height, width, CV_8UC4);
        for (;;) {
            const Clock::time_point now = Clock::now();
            const bool settled = session.pending() == std::nullopt &&
                                 (!options.capture || painted || !session.active());
            if (!loaded && (!wanted_model || settled || now - started > std::chrono::seconds(30))) {
                loaded = now;
            }
            // Shapes under the model's detections, so its boxes frame
            // something. The test models report fixed boxes whatever the
            // pixels.
            if (!painted && session.active() && session.pending() == std::nullopt &&
                platform.captured_region()) {
                const ScreenRegion& region = *platform.captured_region();
                const cv::Rect area(region.left, region.top, region.width, region.height);
                const FrameResult result = session.process(
                    platform.screen()(area).clone(), cv::Point(area.width / 2, area.height / 2));
                for (const Detection& detection : result.detections) {
                    const cv::Rect box = (detection.bbox + area.tl()) & area;
                    const cv::Scalar color = detection.class_id == 0 ? cv::Scalar(60, 150, 240)
                                                                     : cv::Scalar(200, 120, 80);
                    cv::rectangle(platform.screen(), box, color, cv::FILLED, cv::LINE_AA);
                }
                painted = true;
            }

            // The drag: one input event a frame, as a person's would arrive.
            if (loaded && options.drag && drag_frame <= 12) {
                const float x = static_cast<float>(options.drag->x) * options.scale;
                const float y = static_cast<float>(options.drag->y) * options.scale;
                const float dy = static_cast<float>(options.drag->z) * options.scale;
                if (drag_frame == 0) {
                    io.AddMousePosEvent(x, y);
                } else if (drag_frame == 1) {
                    io.AddMouseButtonEvent(0, true);
                } else if (drag_frame <= 11) {
                    io.AddMousePosEvent(x, y + dy * static_cast<float>(drag_frame - 1) / 10.0f);
                } else {
                    io.AddMouseButtonEvent(0, false);
                    loaded = now;  // the picture is taken this long after the drag
                }
                ++drag_frame;
            }

            io.DeltaTime = 1.0f / 60.0f;
            app.update();
            ImGui_ImplOpenGL3_NewFrame();
            ImGui::NewFrame();
            app.draw();
            ImGui::Render();
            glViewport(0, 0, width, height);
            const ImVec4& clear = palette().clear;
            glClearColor(clear.x, clear.y, clear.z, clear.w);
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            glFinish();

            if (loaded && (!options.drag || drag_frame > 12) &&
                std::chrono::duration<double>(Clock::now() - *loaded).count() >=
                    options.seconds) {
                glReadBuffer(GL_BACK);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data);
                break;
            }
            glXSwapBuffers(gl.display, gl.window);
            if (!options.capture) {
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
            }
        }

        cv::Mat bgr;
        cv::flip(pixels, pixels, 0);
        cv::cvtColor(pixels, bgr, cv::COLOR_RGBA2BGR);
        if (!cv::imwrite(options.out, bgr)) {
            std::fprintf(stderr, "error: cannot write %s\n", options.out.c_str());
            exit_code = 1;
        } else {
            std::printf("wrote %s (%dx%d); %s\n", options.out.c_str(), width, height,
                        app.summary(std::chrono::duration<double>(Clock::now() - started).count(),
                                    0).c_str());
        }
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui::DestroyContext();
    return exit_code;
}
