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

#include "app.hpp"
#include "graphics.hpp"
#include "log_buffer.hpp"
#include "session.hpp"
#include "theme.hpp"
#include "win32_platform.hpp"

#include "model_registry.hpp"

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <spdlog/spdlog.h>

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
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

// Inter and Anton from fonts\ next to the executable; Segoe UI, the site's
// own fallback, from the Windows font folder if those are missing.
FontFiles app_fonts() {
    wchar_t buffer[MAX_PATH];
    const DWORD length = ::GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    const std::filesystem::path exe =
        length > 0 && length < MAX_PATH ? std::filesystem::path(buffer) : std::filesystem::path();
    FontFiles files = bundled_fonts(exe.parent_path() / "fonts");
    wchar_t windows[MAX_PATH];
    const UINT windows_length = ::GetWindowsDirectoryW(windows, MAX_PATH);
    if (windows_length > 0 && windows_length < MAX_PATH) {
        const std::filesystem::path system_fonts = std::filesystem::path(windows) / "Fonts";
        files.body[1] = (system_fonts / "segoeui.ttf").u8string();
        files.strong[1] = (system_fonts / "seguisb.ttf").u8string();
    }
    return files;
}

// ---- Command line ----------------------------------------------------------

struct Options {
    std::string models_path = "models.json";
    std::string presets_path = "presets.json";
    bool presets_given = false;  // the default file may be absent
    std::string model_id;        // selected at startup
    std::string preset_name;     // selected at startup
    std::string device;          // "cpu" or "gpu" for this run; empty: the saved choice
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
        "  --device <name>    run models on cpu or gpu for this run (default: the choice\n"
        "                     saved in force-app.json, else gpu if this build has one)\n"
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
            arg != "--device" && arg != "--exit-after") {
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
        } else if (arg == "--device") {
            if (value != "cpu" && value != "gpu") {
                std::fprintf(stderr, "error: --device is cpu or gpu\n");
                return ParseResult::error;
            }
            options.device = value;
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

// ---- Window ----------------------------------------------------------------

constexpr UINT_PTR kModalFrameTimer = 1;

// Set by the window procedure, applied by the loop.
UINT g_resize_width = 0;
UINT g_resize_height = 0;
float g_new_dpi_scale = 0.0f;  // > 0: the window moved to a monitor with another scale

// While the window is dragged or resized, Windows runs its own message loop
// inside DispatchMessage() and ours stops; a timer keeps capture, detection
// and drawing going meanwhile.
std::function<void()>* g_modal_frame = nullptr;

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
        case WM_DPICHANGED: {
            g_new_dpi_scale = static_cast<float>(HIWORD(wparam)) / USER_DEFAULT_SCREEN_DPI;
            const RECT* suggested = reinterpret_cast<const RECT*>(lparam);
            ::SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                           suggested->right - suggested->left, suggested->bottom - suggested->top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_ENTERSIZEMOVE:
            ::SetTimer(hwnd, kModalFrameTimer, USER_TIMER_MINIMUM, nullptr);
            return 0;
        case WM_EXITSIZEMOVE:
            ::KillTimer(hwnd, kModalFrameTimer);
            return 0;
        case WM_TIMER:
            if (wparam == kModalFrameTimer && g_modal_frame != nullptr) {
                (*g_modal_frame)();
                return 0;
            }
            break;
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

BOOL CALLBACK collect_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    reinterpret_cast<std::vector<HMONITOR>*>(data)->push_back(monitor);
    return TRUE;
}

// The capture works on the primary monitor, and the preview must not be
// inside the captured region: open on another monitor when there is one.
HMONITOR choose_monitor() {
    std::vector<HMONITOR> monitors;
    ::EnumDisplayMonitors(nullptr, nullptr, collect_monitor, reinterpret_cast<LPARAM>(&monitors));
    for (HMONITOR monitor : monitors) {
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (::GetMonitorInfoW(monitor, &info) && (info.dwFlags & MONITORINFOF_PRIMARY) == 0) {
            return monitor;
        }
    }
    return ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
}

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
    const HMONITOR monitor = choose_monitor();
    float ui_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(monitor);
    MONITORINFO monitor_info{};
    monitor_info.cbSize = sizeof(monitor_info);
    ::GetMonitorInfoW(monitor, &monitor_info);
    const RECT work = monitor_info.rcWork;
    const int width = std::min(static_cast<int>(1400 * ui_scale), int(work.right - work.left));
    const int height = std::min(static_cast<int>(860 * ui_scale), int(work.bottom - work.top));

    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_CLASSDC;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = ::GetModuleHandleW(nullptr);
    window_class.lpszClassName = L"force-app";
    ::RegisterClassExW(&window_class);
    HWND hwnd = ::CreateWindowW(window_class.lpszClassName, L"force-app", WS_OVERLAPPEDWINDOW,
                                work.left + (work.right - work.left - width) / 2,
                                work.top + (work.bottom - work.top - height) / 2, width, height,
                                nullptr, nullptr, window_class.hInstance, nullptr);
    if (hwnd == nullptr) {
        spdlog::critical("CreateWindow failed (error {})", ::GetLastError());
        return 1;
    }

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
        spdlog::info("{}", load_fonts(app_fonts()));
        apply_theme(ui_scale);
        ImGui_ImplWin32_Init(hwnd);
        ImGui_ImplDX11_Init(graphics.device.Get(), graphics.context.Get());

        {
            // Destroyed before the graphics device and ImGui: the session
            // joins ModelSwitcher's worker, the platform releases the
            // preview texture.
            DetectionSession session(std::move(models), std::move(presets));
            Win32Platform platform(graphics.device.Get(), graphics.context.Get(), hwnd);
            App app(session, *log, platform, ui_scale,
                    RegistryFiles{options.models_path, options.presets_path,
                                  options.presets_given},
                    registry_error);
            // The resolutions and the device, kept between runs. Before the
            // first selection, so the first model is built on that device.
            app.use_settings_file("force-app.json");
            if (!options.device.empty()) {
                app.set_device_choice(options.device, false);
            }
            if (!options.preset_name.empty()) {
                session.select_preset(options.preset_name);
            } else if (!options.model_id.empty()) {
                session.select_model(options.model_id);
            }
            if (options.start_capture) {
                app.start_capture();
            }

            const Clock::time_point started = Clock::now();
            std::uint64_t iterations = 0;
            bool done = false;
            bool in_frame = false;

            // Loop steps 2 to 4. Also run by the timer while the window is
            // dragged or resized.
            std::function<void()> frame = [&]() {
                if (done || in_frame) {
                    return;
                }
                in_frame = true;
                ++iterations;
                const double elapsed =
                    std::chrono::duration<double>(Clock::now() - started).count();
                if (options.exit_after_s > 0.0 && elapsed >= options.exit_after_s) {
                    spdlog::info("{}", app.summary(elapsed, iterations));
                    done = true;
                    in_frame = false;
                    return;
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
                    in_frame = false;
                    return;
                }
                graphics.occluded = false;
                if (g_resize_width != 0 && g_resize_height != 0) {
                    graphics.resize(g_resize_width, g_resize_height);
                    g_resize_width = g_resize_height = 0;
                }
                if (g_new_dpi_scale > 0.0f) {
                    ui_scale = g_new_dpi_scale;
                    g_new_dpi_scale = 0.0f;
                    apply_theme(ui_scale);
                    app.set_ui_scale(ui_scale);
                }

                ImGui_ImplDX11_NewFrame();
                ImGui_ImplWin32_NewFrame();
                ImGui::NewFrame();
                app.draw();
                ImGui::Render();

                const ImVec4& background = palette().clear;
                const float clear[4] = {background.x, background.y, background.z, background.w};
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
                in_frame = false;
            };
            g_modal_frame = &frame;

            while (!done) {
                // 1. UI input. Dragging the window runs frame() from here,
                // through the timer.
                MSG msg;
                while (::PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
                    ::TranslateMessage(&msg);
                    ::DispatchMessageW(&msg);
                    if (msg.message == WM_QUIT) {
                        done = true;
                    }
                }
                frame();
            }
            g_modal_frame = nullptr;
        }

        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(window_class.lpszClassName, window_class.hInstance);
    return exit_code;
}
