# force-app

A Windows app that runs [force](https://github.com/anphrax211-dotcom/force)'s
screen capture through [force-2](https://github.com/anphrax211-dotcom/force-2)'s
detector and shows the result live in a Dear ImGui window (Win32 + Direct3D 11):
the captured region, the detections, and the target `select_target()` picks.

The app only displays what it detects. It sends no input to, and controls
nothing in, any other application.

| Path | Contents |
| --- | --- |
| `src/main.cpp` | Window, Direct3D 11 device, ImGui setup, the UI and the loop (Windows only) |
| `src/preview_texture.hpp`, `.cpp` | Copies each captured frame into a dynamic D3D11 texture for `ImGui::Image` (Windows only) |
| `src/session.hpp`, `.cpp` | `DetectionSession`: model and preset selection, the frame-boundary swap, `infer()` + `select_target()` per frame, the status fields (portable) |
| `src/geometry.hpp`, `.cpp` | Screen ↔ capture-region coordinates, region centering, preview scaling (portable) |
| `src/log_buffer.hpp`, `.cpp` | spdlog sink that keeps recent log lines for the window and spots force's capture-loss reports (portable) |
| `tests/app_core_test.cpp` | Tests for the portable code, with small synthetic models |
| `tests/data/`, `tests/make_test_models.py` | Those models, their `models.json`/`presets.json`, and the script that makes them |
| `external/force`, `external/force-2` | Git submodules |

## Getting the code

```powershell
git clone --recursive https://github.com/anphrax211-dotcom/force-3
# or, in an existing clone:
git submodule update --init
```

The submodules are pinned to branches that are **not yet merged** into those
repositories' default branches, because the app needs what they add:

| Submodule | Branch | Commit | Needed for |
| --- | --- | --- | --- |
| `external/force` | `claude/inspiring-ptolemy-fml3hr` | `db4ce18` | `grab()` skipping pointer-only and empty-dirty-rect frames, no `Sleep`, `get_avg_wait_ms()`/`get_avg_copy_ms()` |
| `external/force-2` | `claude/model-swap-presets` | `7292e2c` | `DetectionParams`, class-name accessors, `models.json`/`presets.json`, `ModelSwitcher` |

Once those branches merge, point the submodules at the merged commits
(`git -C external/force checkout <commit>`, then commit the submodule change).
`FORCE_SOURCE_DIR` and `FORCE2_SOURCE_DIR` build against other checkouts instead.

## Requirements

- Windows 10 or later, Visual Studio 2019+ (MSVC), CMake 3.20+.
- [vcpkg](https://vcpkg.io). This repository's `vcpkg.json` lists everything
  for all three projects: `opencv4`, `spdlog`, and
  `imgui[win32-binding,dx11-binding]`. In manifest mode vcpkg reads only the
  top-level manifest, not the submodules' own `vcpkg.json` files.
- ONNX Runtime, as described in force-2's README: extract a release
  (`onnxruntime-win-x64-gpu-<version>.zip` for CUDA) and pass its folder as
  `ONNXRUNTIME_ROOT`. For `"device": "cuda"` models, the CUDA and cuDNN versions
  that release needs must be installed, with their DLLs on `PATH`.

## Build

```powershell
cmake -B build -S . `
  -DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake `
  -DONNXRUNTIME_ROOT=C:/libs/onnxruntime-win-x64-gpu-1.32.0
cmake --build build --config Release
ctest --test-dir build -C Release        # app_core_test
```

- force and force-2 are built with `add_subdirectory` from their own
  CMakeLists files, unchanged. Only their libraries (`screen_capture`,
  `detector`) are built; their test harnesses stay out of the default build.
- The build copies the ONNX Runtime DLLs (the CUDA provider's included) next to
  `force_app.exe` and `app_core_test.exe`.
- Without vcpkg's imgui, CMake fetches Dear ImGui v1.93.1 and builds its Win32
  and DX11 backends itself.
- The portable part (`app_core`, `app_core_test`) also builds on Linux:
  `cmake -B build -S . -DONNXRUNTIME_ROOT=<onnxruntime-linux-x64-...>` and
  `cmake --build build --target app_core_test`. `force_app` and force's
  `screen_capture` are skipped there.

## Run

```powershell
.\build\Release\force_app.exe --models models.json --presets presets.json
.\build\Release\force_app.exe --models models.json --preset a-default
```

| Option | Meaning |
| --- | --- |
| `--models <file>` | Model registry, default `models.json`. Format: force-2's README, "Models and presets". |
| `--presets <file>` | Presets, default `presets.json`. The default file is optional: without it the app runs with no presets. A file named here must exist. |
| `--model <id>` | Start building this model at startup. |
| `--preset <name>` | Apply this preset at startup (building its model). Not with `--model`. |

- With neither option, no model is loaded. Capture and preview work; nothing is
  detected until a model is chosen.
- A registry or presets file that does not load is shown in the window with
  the loader's message (file, entry and field). The app still starts.
- The app is a console program: the console shows the same log as the
  window's Log panel.
- **Keep the app window outside the capture region.** The default region is
  640×640 at the center of the primary monitor, and the window opens at
  (100, 100), so it can overlap that region. Then the preview captures itself:
  every frame differs, so `grab()` never reports a static screen, and the
  detector sees its own overlay. Move the window to another monitor or
  out of the region, or move the region.

## The window

### Capture

**Start capture** creates a `ScreenCapture` for the region in the *Capture
region* panel. **Stop capture** destroys it (and with it the Desktop
Duplication session). The line under the button shows:

| Text | Meaning |
| --- | --- |
| `Capturing: N frames/s, wait W ms, copy C ms` | New frames are arriving. *frames/s* counts frames `grab()` returned (only changed ones). *wait* and *copy* are force's `get_avg_wait_ms()` and `get_avg_copy_ms()`. |
| `Capturing; nothing changed in the region for N s` | `grab()` has returned `false` for over a second: a static screen, or only pointer moves or changes outside the region. Normal; the last frame stays on screen. |
| `Capture interrupted N s ago; force is retrying:` + force's message | force logged lost access or a failed reinitialization (resolution or orientation change, UAC prompt, secure desktop, a full-screen exclusive app) and no frame has arrived since. force retries by itself. The line clears on the next frame, or when force logs `Desktop Duplication recovered`. |
| `Capture starting...` | Started, no frame yet. |

A `ScreenCapture` that cannot be created (for example a region outside the
monitor) shows its error in red under the dropdowns. The app keeps running.

### Model dropdown

Lists every model in `models.json` as `name (id)`. Choosing one:

- **Another model**: the build (load, ONNX Runtime session, warm-up) runs on
  force-2's `ModelSwitcher` worker thread. The current model keeps detecting
  meanwhile, and a `Building ... (N s); 'id' keeps running` line shows what is
  building and for how long. The new
  model is swapped in between two frames, with no preset (all classes
  reported; conf, iou and max distance keep their current values). A newer
  choice replaces a pending one: the latest wins.
- **The model already running**: cancels any pending build and clears the
  preset, so every class is reported again. Nothing is rebuilt.
- **A build that fails**: the error is shown in red and logged, and the
  current model keeps running. The app never exits on a failed build.

### Preset dropdown

Lists every preset in `presets.json` as `name  [model id]`. Choosing one:

- **Preset for the running model**: applied at once, on the UI thread. Its
  `target_classes` are resolved against the running model's class names. A
  name or id the model does not have is shown as an error, and the current
  preset stays. Any pending build is cancelled.
- **Preset for another model**: that model is built on the worker thread. The
  preset is applied in the same frame the model is swapped in, with its
  target classes resolved against the new model. Until then the old model
  and its settings stay in effect. If the build fails, neither changes.
- A preset sets only the fields it has: `conf`, `iou` and `max_distance` set
  the sliders, and `region` moves the capture region (through
  `ScreenCapture::set_region()` while capturing). Fields it leaves out keep
  their current values.

### Detection

`conf` and `iou` (0–1) and `max distance` (screen pixels, `auto` = −1 = half
the frame's shorter side). They apply from the next frame, also to the frame
already on screen. A preset overwrites them, and they can be changed after it.

### Capture region

`left`, `top`, `width`, `height` in primary-monitor pixels. **Apply region**
calls `ScreenCapture::set_region()` while capturing. A region it rejects is
shown as an error, and the edit fields go back to the region in use. Stopped,
**Set region** sets the region the next **Start capture** uses. **Center on
reference point** centers a region of the current size on the reference point
and keeps it on the monitor.

**Custom reference point** sets the screen point targets are measured from.
The default is the primary monitor's center. A warning shows when the point is
outside the captured region.

### Active model

The fields of the active-model log line: id and name, path, effective input
size (and the size requested in `models.json`), `provider()` (and the device
requested), class count and class-name source, preset, target classes,
conf/iou/max distance, build time, and the average inference time.

The same line is logged each time the active model or preset changes (this one is from
`app_core_test`):

```
active model [preset 'b-green' (model 'game_b')]: 'game_b' ("Game B", tests/data/model_b.onnx) | input 640 | CPUExecutionProvider (requested cpu) | 3 classes, names given | preset b-green | targets green (1) | conf 0.30, iou 0.50, max_distance 150 | built in 70.4 ms | previous 'game_a'
```

### Errors and log

Errors show in red under the dropdowns: a registry that did not load, the
last failed build or preset, and capture errors (the last two with
**Dismiss**). *Log* shows the last 500 log lines,
from all threads.

### Preview

The captured frame, scaled to fit (at most 2×), with every detection (box,
class name, confidence), the target in red with a line from the reference
point, and the reference point with the max-distance circle. The line above
gives the frame size and position, the inference time, the detection count,
and the target in both frame and screen coordinates.

## The loop

One thread runs the UI, the capture and inference, as agreed: `ScreenCapture`
and `OnnxDetector` are each used from that thread only, so swapping models at
a frame boundary needs no lock. `ModelSwitcher` builds models on its own worker
thread. Each iteration:

1. Handle window messages (UI input).
2. `DetectionSession::poll()`: if a build finished, swap it in, apply its
   preset (and its region), and log the active-model line. A failed build sets
   the error and changes nothing else.
3. `grab()`. On a new frame: upload it to the preview texture, then
   `infer(frame, {conf, iou, target classes})` and `select_target()`. The last
   frame is processed again when the model, the preset, a slider or the
   reference point changes, so the overlay always matches the current
   settings.
4. Build the UI, render, `Present(1, 0)`.

Pacing: `grab()` waits up to 8 ms for a new desktop frame and returns `false`
on a static screen (and during force's backoff after an error). Vsync
`Present(1, 0)` paces the loop to the refresh rate, so `grab()` returning
`false` does not spin. While the window is minimized or occluded nothing is
drawn, and the loop keeps capturing and detecting, paced by `grab()`'s wait.
Stopped and minimized, it sleeps 10 ms per iteration.

A separate capture thread would only be worth adding if inference makes the
UI sluggish. The *Active model* panel's average inference time shows when
that is the case.

### Coordinates

The frame's pixel (0, 0) is the capture region's top-left corner. The
reference point is a screen point, so before `select_target()` it is
converted to frame coordinates by subtracting `(region.left, region.top)`
(`screen_to_frame()`), using the region the frame was actually captured
from. The frame center equals the reference point only when the region is
centered on it. `app_core_test` checks this with a region at (300, 100): the
screen point (500, 340) becomes frame point (200, 240), and the detection
nearest to that is picked, not the one nearest to (500, 340).

Class names are always read from the active model
(`active()->detector->class_names()`); the app keeps no copy. Labels are drawn
only for a result made by the model currently active.

## What was checked, and what needs a Windows run

Checked in a Linux environment (no Windows, no GPU, no display):

- `app_core_test`: **164 checks pass**, built with `-Wall -Wextra -Wpedantic`
  and no warnings, and again under ThreadSanitizer with no reports. It runs
  force-2's real `OnnxDetector` and `ModelSwitcher` (ONNX Runtime, CPU) on
  synthetic models: model swaps, same-model and cross-model presets, failed
  builds (model and preset) that keep the current model, latest-wins and
  cancel, destroying the session during a build, the status fields and log
  line, and the screen-to-frame conversion.
- Windows cross-compile (MinGW-w64, `-Wall -Wextra -Wpedantic`): CMake
  configures the full Windows build (force, force-2, ImGui fetched, the app)
  and every object compiles: `main.cpp`, `preview_texture.cpp`, the app core,
  force's `capture.cpp`, force-2's sources, ImGui and its Win32/DX11 backends.
  The link was attempted against stand-in OpenCV and ONNX Runtime libraries
  (no Windows builds of those are available here). Its only unresolved symbols
  were OpenCV's and ONNX Runtime's. All Direct3D 11, DXGI, DWM and Win32
  symbols resolved.

Not run here; these need Windows:

- The window, the UI, DPI scaling, and input.
- The Direct3D 11 device, the swap chain, the preview texture upload, and resize.
- Real capture: Desktop Duplication, `set_region()` while capturing, the
  static-screen path, and the pacing (8 ms `grab()` wait + vsync).
- Capture access loss and recovery (resolution change, UAC, full-screen apps)
  and how the status line shows it.
- A real YOLO model, the CUDA execution provider, and build and inference
  times on a GPU.
- MSVC compilation, the real link against vcpkg's OpenCV, spdlog and imgui,
  and the ONNX Runtime DLL copy.

## Notes

- force reports lost capture access only through its log. The app watches
  force's log messages (`log_buffer.cpp`) to show it, so a change to that
  wording in force would silently disable the *interrupted* status. A small
  status accessor on `ScreenCapture` (for example the last error and whether
  it is reinitializing) would remove that dependence. That is a change to
  force, proposed separately and not made here.
- Peak memory during a switch is two models: the current one stays loaded
  until the new one is swapped in.
