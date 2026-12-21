# force-app

A Windows app that runs [force](https://github.com/anphrax211-dotcom/force)'s
screen capture through [force-2](https://github.com/anphrax211-dotcom/force-2)'s
detector and shows the result live in a Dear ImGui window (Win32 + Direct3D 11):
the captured region, the detections, and the target `select_target()` picks.

The app only displays what it detects. It sends no input to, and controls
nothing in, any other application.

| Path | Contents |
| --- | --- |
| `src/main.cpp` | Command line, window, ImGui setup and the loop (Windows only) |
| `src/app.hpp`, `.cpp` | `App`: the UI panels, capture, snapshots, and each frame's capture → detect step (portable, through `Platform`) |
| `src/platform.hpp` | `Platform` and `FrameSource`: what `App` needs from the system (capture, preview texture, window position) |
| `src/theme.hpp`, `.cpp` | The ImGui style, the colors the app draws with, and font loading |
| `src/widgets.hpp`, `.cpp` | The app's own controls on top of ImGui: the chrome button, range sliders, section headings, pills, message boxes |
| `src/win32_platform.hpp`, `.cpp` | `Platform` for Windows: force's `ScreenCapture`, the preview texture, the window (Windows only) |
| `src/graphics.hpp`, `.cpp` | The Direct3D 11 device and swap chain (Windows only) |
| `src/preview_texture.hpp`, `.cpp` | Copies each captured frame into a dynamic D3D11 texture for `ImGui::Image` (Windows only) |
| `tools/ui_shot.cpp` | Renders the app's window to a PNG on Linux, see [Looking at the window without Windows](#looking-at-the-window-without-windows) |
| `src/session.hpp`, `.cpp` | `DetectionSession`: model and preset selection, the frame-boundary swap, target classes, `infer()` + `select_target()` per frame, the status fields (portable) |
| `src/capture_status.hpp`, `.cpp` | The capture state shown in the window: running, idle, interrupted (portable) |
| `src/json_export.hpp`, `.cpp` | The JSON for **Copy as preset**, snapshots and `force-app.json` (portable) |
| `src/geometry.hpp`, `.cpp` | Screen ↔ capture-region coordinates, overlap, region centering, preview scaling, stretched resolutions and the FOV region (portable) |
| `src/log_buffer.hpp`, `.cpp` | spdlog sink that keeps recent log lines for the window and spots force's capture-loss reports (portable) |
| `assets/fonts/` | Inter and Anton, with their licenses (SIL Open Font License 1.1). The build copies them to `fonts\` next to `force_app.exe` |
| `tests/app_core_test.cpp` | Tests for the portable code, with small synthetic models |
| `tests/data/`, `tests/make_test_models.py` | Those models, their `models.json`/`presets.json`, and the script that makes them |
| `.github/workflows/windows.yml` | Windows build, tests and smoke run on GitHub Actions; uploads `force_app.exe` |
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
- ONNX Runtime, as a folder with `include/` and `lib/`, passed as
  `ONNXRUNTIME_ROOT`. The build you pick decides what the
  [Device](#device) switch offers:
  - **DirectML** (the one the Windows CI uses): the CPU and any DirectX 12 GPU,
    AMD, Intel or NVIDIA. Microsoft publishes it only as NuGet packages, and
    **1.24.4 is the last version**: newer ONNX Runtime releases have no
    DirectML build. A `.nupkg` is a zip. From
    [`Microsoft.ML.OnnxRuntime.DirectML` 1.24.4](https://www.nuget.org/packages/Microsoft.ML.OnnxRuntime.DirectML/1.24.4),
    copy `build/native/include/*` to `include/` and `runtimes/win-x64/native/*`
    to `lib/`. From
    [`Microsoft.AI.DirectML` 1.15.4](https://www.nuget.org/packages/Microsoft.AI.DirectML/1.15.4),
    copy `bin/x64-win/DirectML.dll` to `lib/` too, so the build ships it next
    to the app. The CI's *Download ONNX Runtime (DirectML)* step does exactly
    this.
  - CPU only, or CUDA (NVIDIA only): a release zip from
    [the releases page](https://github.com/microsoft/onnxruntime/releases),
    extracted as is. For 1.32.0:
    - `onnxruntime-win-x64-1.32.0.zip`: CPU only.
    - `onnxruntime-win-x64-gpu_cuda12-1.32.0.zip`: CUDA 12. Use this one for a
      GTX 10xx (Pascal) or older GPU: CUDA 13 no longer supports them.
    - `onnxruntime-win-x64-gpu_cuda13-1.32.0.zip`: CUDA 13, for newer GPUs.

    force-2's README names the GPU package `onnxruntime-win-x64-gpu-<version>.zip`;
    1.32.0 has no package by that name. For CUDA, install the CUDA and cuDNN
    versions that ONNX Runtime's CUDA execution provider page lists for that
    release, with their DLLs on `PATH`.

  One ONNX Runtime build has DirectML or CUDA, not both.

## Build

```powershell
cmake -B build -S . `
  -DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake `
  -DONNXRUNTIME_ROOT=C:/libs/onnxruntime-dml-1.24.4
cmake --build build --config Release
ctest --test-dir build -C Release        # app_core_test
```

- force and force-2 are built with `add_subdirectory` from their own
  CMakeLists files, unchanged. Only their libraries (`screen_capture`,
  `detector`) are built; their test harnesses stay out of the default build.
- The build copies every DLL in the ONNX Runtime folder's `lib/`
  (`DirectML.dll`, or the CUDA provider's, included) next to
  `force_app.exe` and `app_core_test.exe`, and `assets/fonts` to `fonts\`
  next to `force_app.exe`.
- Without vcpkg's imgui, CMake fetches Dear ImGui v1.93.1 and builds its Win32
  and DX11 backends itself.
- No Windows machine to build on: every push builds the app on GitHub
  Actions, see [Windows CI](#windows-ci).
- The portable part (`app_core`, `app_core_test`) also builds on Linux:
  `cmake -B build -S . -DONNXRUNTIME_ROOT=<onnxruntime-linux-x64-...>` and
  `cmake --build build --target app_core_test`. `force_app` and force's
  `screen_capture` are skipped there.

### Looking at the window without Windows

`ui_shot` runs the app's own `App`, theme and `DetectionSession` on Linux with
ImGui's OpenGL 3 backend, and writes the window to a PNG. Only the platform
differs: the captured screen is a still image (a drawn one by default, or
`--image`), so the capture's frames/s and timings describe that stand-in.

```sh
sudo apt install xvfb libgl-dev libx11-dev
cmake -B build -S . -DONNXRUNTIME_ROOT=<onnxruntime-linux-x64-...> -DFORCE_APP_BUILD_UI_SHOT=ON
cmake --build build --target ui_shot
xvfb-run -s "-screen 0 2560x1600x24" build/ui_shot --models tests/data/models.json \
  --presets tests/data/presets.json --preset a-all --capture --scale 1.5 --out window.png
```

`--size 1400x860` (the app's default window) and `--scale` (1 = 96 DPI) set
the size; `--fonts <dir>` picks the fonts (default `assets/fonts`). `--game
1440x1080` (with `--bars` for black bars) renders a stretched game: the
stand-in screen is scaled to that size, as the desktop is while such a game
runs. `--fov <px>` sets the FOV, `--device cpu|gpu` the device as the app's option
does, and `--drag <x>,<y>,<dy>` sends a mouse press,
move and release through ImGui, for checking the FOV map's drag or clicking a
control. `--help`
lists the rest. CMake fetches Dear ImGui v1.93.1 for it;
the Windows build uses vcpkg's imgui, so the two can differ slightly.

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
| `--capture` | Start capturing at startup. |
| `--device <cpu\|gpu>` | Run models on the CPU or the GPU for this run, without saving the choice. Default: the choice saved in `force-app.json`, else the GPU when the ONNX Runtime build has one. See [Device](#device). |
| `--exit-after <s>` | Exit after `s` seconds, logging one summary line: loop iterations, frames captured and processed, model, preset, FOV radius, capture state, last result, errors. For smoke tests. |

- With neither option, no model is loaded. Capture and preview work; nothing is
  detected until a model is chosen.
- A registry or presets file that does not load is shown in the window with
  the loader's message (file, entry and field). The app still starts.
- The app is a console program: the console shows the same log as the
  window's Log panel.
- The *Resolution* settings and the *Device* choice are kept in
  `force-app.json` in the current folder, written when they change. A file that does not load is reported in
  the window, and the defaults are used.
- **Keep the app window outside the capture region.** Inside it, the preview
  captures itself: every frame differs, so `grab()` never reports a static
  screen, and the detector sees its own overlay. The app opens on a second
  monitor when there is one (capture is of the primary monitor), and shows a
  warning whenever its window overlaps the capture region. On a single monitor,
  the default 640×640 capture at the center (a 320 px FOV) and the window
  overlap: move one of them.

## The window

Black and silver: Inter for text, Anton for the name in the corner. The fonts
load from `fonts\` next to `force_app.exe`; without that folder the app uses
Windows' Segoe UI, and failing that ImGui's own font. The console's
`fonts: ...` line says which files it loaded.

A header row, then two panels. The header shows the running model and its
execution provider, the capture numbers and the capture state. The left panel
holds the controls in folding sections (click a heading to fold it). The right
panel is the preview. The line between the panels can be dragged to widen the
controls.

### Capture

**Start capture** creates a `ScreenCapture` for the FOV's capture region (see
[FOV](#fov)). **Stop capture** destroys it (and with it the Desktop
Duplication session). The header's right end shows the state:

| Header | Meaning |
| --- | --- |
| `LIVE`, `N fps · wait W ms · copy C ms` | New frames are arriving. *fps* counts frames `grab()` returned (only changed ones). *wait* and *copy* are force's `get_avg_wait_ms()` and `get_avg_copy_ms()`. |
| `IDLE`, `no change for N s` | `grab()` has returned `false` for over a second: a static screen, or only pointer moves or changes outside the region. Normal; the last frame stays on screen. |
| `INTERRUPTED`, `N s ago` | force logged lost access or a failed reinitialization (resolution or orientation change, UAC prompt, secure desktop, a full-screen exclusive app) and no frame has arrived since. A yellow box under the button gives force's message. force retries by itself. This clears on the next frame, or when force logs `Desktop Duplication recovered`. |
| `STARTING` | Started, no frame yet. |
| `STOPPED` | Not capturing. |

A `ScreenCapture` that cannot be created (for example a region outside the
monitor) shows its error in a red box under the button. The app keeps
running.

A yellow box under the button shows while this window overlaps the capture
region (the region in use, or the one the next start will use).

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
- **A build that fails**: the error is shown in a red box and logged, and the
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
- A preset sets only the fields it has: `conf` and `iou` set the sliders,
  `max_distance` the FOV radius (`-1`: the largest circle on the screen).
  Fields it leaves out keep their current values.
- The capture always follows the FOV circle (see [FOV](#fov)), so a preset's
  `region` cannot place it. Only the region's size counts: a preset with a
  `region` and no `max_distance` gets the largest circle inside that region as
  its FOV. With a `max_distance`, the region is not used. The log says which.
- `(edited)` after the preset's name: the sliders or the classes have been
  changed since it was applied.

Two icon buttons follow the Preset dropdown:

- **Copy** (two sheets) opens a small box: type a name (default
  `<model id>-custom`) and press **Copy to clipboard** or Enter. It puts a
  `presets.json` entry with the current settings on the clipboard: the name,
  the model, the checked classes (by name, or by id for generated names),
  conf, iou, and the FOV radius as `max_distance`. No `region` is written: the
  FOV sets the capture. Paste it into the `"presets"` list and press reload.
  The app does not write `presets.json` itself: rewriting it would lose its
  formatting and any keys the loader does not know. The entry loads back
  through force-2's loader (`app_core_test` checks this).
- **Reload** (a circular arrow) reads `models.json` and `presets.json` again,
  so edits to them need no restart. Its tooltip names the two files. If either does not load, the error is shown and the
  lists in use stay. The running model and preset are not touched: to rebuild
  a model whose entry changed, choose it again.

### Device

The row under the preset: **CPU** or **GPU**. The GPU button names what the
ONNX Runtime build has: **GPU (DirectML)** for the DirectML build (any
DirectX 12 GPU: AMD, Intel or NVIDIA; the build the Windows CI makes), **GPU
(CUDA)** for a CUDA build (NVIDIA only). With a CPU-only ONNX Runtime the row
is greyed out on CPU, and a line under it says the build has no GPU support.

- Clicking the other side rebuilds the running model on that device, on the
  worker thread like a model change: the current model keeps detecting
  meanwhile, and the preset, the target classes and conf, iou and max distance
  carry over. Clicking back before the build finishes cancels it. A model or
  preset chosen meanwhile is built on the new device.
- The choice applies to every model. The app ignores `"device"` in
  `models.json`.
- The GPU can fail to start: no DirectX 12 GPU, a driver problem, or for
  CUDA, missing CUDA or cuDNN DLLs. The model then runs on the CPU, the line
  under the row starts with *CPU* instead of *DirectML* or *CUDA*, a yellow
  line says the GPU did not start, and the log gives ONNX Runtime's reason.
- DirectML uses the high-performance GPU when there are several (a laptop's
  discrete GPU over its integrated one). It does not use software adapters,
  so a machine with no GPU, such as the CI runner, falls back to the CPU.
- The choice is saved in `force-app.json` (`"device": "gpu"` or `"cpu"`).
  With no saved choice, the app starts on the GPU when the build has one.
  `--device` overrides it for one run without saving.

Under the row, one line gives what the running model runs on (CPU, DirectML
or CUDA), its build time and its average inference time. The rest of its
details are under [Advanced](#advanced).

### Detection

*confidence* (0–1) applies from the next frame, also to the frame already on
screen. A preset overwrites it, and it can be changed after it. iou is under
[Advanced](#advanced); the max distance is the FOV radius, in the *FOV*
section.

*classes* is a dropdown. Its button reads **All classes**, the checked names
(up to two), or `N of M classes`. Inside, **All classes** reports every class
again, and the running model's classes each have a checkbox: only checked
classes are reported. At least one stays checked (an empty filter means every
class in force-2's `ClassFilter`), so the last checked class is greyed out. A
preset or a model change replaces the selection.

### FOV

One circle around the reference point sets both what is captured and what can
be the target:

- The capture region is the circle's bounding box, kept on the monitor (moved
  near an edge, clipped where larger than the monitor).
- Only detections whose center is inside the circle can be the target: its
  radius is the `max_distance` given to force-2's `select_target()`.

The map shows the screen, the capture region and the circle. **Drag it up to
grow the circle, down to shrink it**: the ring follows the pointer. The
*radius* slider does the same, from 8 px to the largest circle on the screen.
`auto` (a preset's `max_distance: -1`) is that largest circle. The app starts
at 320 px, a 640×640 capture.

While the circle is being resized, the capture region follows at most every
quarter second, and once more when the drag ends: each `set_region()` makes
force log a line and recreate its staging copy. A region force refuses is
shown as an error and not retried until the circle or the desktop size changes.

The map's tooltip gives the capture region. The circle's center, the point
targets are measured from, is the primary monitor's center unless set under
[Advanced](#advanced). A red box shows when that point is outside the region
being captured.

### Resolution

For a game that runs at a lower resolution than the monitor, scaled up to fill
it ("stretched"):

- **game**: the game's resolution, from a list of common ones or typed in.
  **Same as screen** turns stretching off.
- **scaling**: **Stretched** fills the screen, scaling across and down
  separately (1440x1080 on 1920x1080: 1.33× across). **Black bars** scales
  evenly as far as it fits.

When scaled, a line under these gives the factors and the circle's size in
game pixels. The monitor's real resolution (*screen*) is under
[Advanced](#advanced): it defaults to the desktop's size when the app starts,
so start it outside the game, or type it in there.

While such a game runs, Windows' desktop, and so the capture, is in the
game's pixels, but the player sees them scaled. The app measures the FOV and
target distances in screen pixels, as the player sees them: the circle is
round on the screen, an ellipse in the game's pixels (a 320 px circle is
480×640 game pixels at 1.33× across). The target is chosen by scaling each
detection's center and the reference point to screen pixels, rounded to the
nearest pixel, before `select_target()`. The preview is drawn stretched the
same way.

The game's resolution is not detected. While capturing, a warning shows if the
desktop's size is not the game's set here (the game is not running, or the
setting is wrong): the circle is then not round on the screen. A game that
stretches its own picture while the desktop stays at the screen's resolution
needs **Same as screen**: the captured pixels are already the screen's.

### Advanced

Folded when the app starts. It holds what is seldom changed:

- *iou* (0–1): how much two boxes of one class may overlap before force-2's
  non-maximum suppression keeps only the more confident. 0.45 is the usual
  value. Like confidence, it applies from the next frame and a preset sets it.
- *reference*: **Custom point** moves the FOV circle's center, which is also
  the point targets are measured from, to the x, y typed under it. Unchecked,
  it is the primary monitor's center. The line under it gives the point in use.
- *screen*: the monitor's real resolution (see [Resolution](#resolution)).
- *Active model*: the details below.

### Active model

Under *Advanced*: the fields of the active-model log line: id and name, path,
effective input size (and the size requested in `models.json`), `provider()` (and the device
requested), class count and class-name source, preset, target classes,
conf/iou/max distance, build time, and the average inference time.

The same line is logged each time the active model or preset changes (this one is from
`app_core_test`):

```
active model [preset 'b-green' (model 'game_b')]: 'game_b' ("Game B", tests/data/model_b.onnx) | input 640 | CPUExecutionProvider (requested cpu) | 3 classes, names given | preset b-green | targets green (1) | conf 0.30, iou 0.50, max_distance 150 | built in 70.4 ms | previous 'game_a'
```

### Errors and log

Errors show in red boxes under the Start/Stop button: a registry that did not load, the
last failed build or preset, and capture, preview and snapshot errors (all but
the first with **Dismiss**). The last copy, reload or snapshot is confirmed in
green. *Log*, folded when the app starts, shows the last 500 log lines, from
all threads.

### Preview

The captured frame, scaled to fit (at most 2×), with every detection (box,
class name, confidence), the target in red with a line from the reference
point, and the reference point with the FOV circle. A stretched game's frame
is drawn stretched, as the screen shows it. The labels above it give the
frame size and position, the stretch, the inference time, the detection
count, and the target in both frame and screen coordinates. Before the first
frame the panel shows a placeholder.

**Save snapshot** writes the frame as captured (no overlay) to
`snapshots\snapshot-<date>-<time>-<n>.png` under the current folder, and next
to it a `.json` with the time, region, model, preset, settings, the FOV radius
and stretch, reference point, and every detection and the target (class id and name, confidence, box, center
in frame and screen coordinates). Useful for seeing why the model missed or
misfired, and as material for retraining.

## The loop

One thread runs the UI, the capture and inference, as agreed: `ScreenCapture`
and `OnnxDetector` are each used from that thread only, so swapping models at
a frame boundary needs no lock. `ModelSwitcher` builds models on its own worker
thread. Each iteration:

1. Handle window messages (UI input).
2. `DetectionSession::poll()`: if a build finished, swap it in, apply its
   preset, and log the active-model line. The capture region follows the FOV
   circle (a preset's region only sizes it, see [FOV](#fov)). A failed build sets
   the error and changes nothing else.
3. `grab()`. On a new frame: upload it to the preview texture, then
   `infer(frame, {conf, iou, target classes})` and `select_target()`. The last
   frame is processed again when the model, the preset, a slider or the
   reference point changes, so the overlay always matches the current
   settings.
4. Build the UI, render, `Present(1, 0)`.

While the window is dragged or resized, Windows runs its own message loop and
the app's loop stops; a timer runs steps 2–4 meanwhile, so the preview keeps
updating. When the window moves to a monitor with another scale, the UI is
rescaled.

Pacing: `grab()` waits up to 8 ms for a new desktop frame and returns `false`
on a static screen (and during force's backoff after an error). Vsync
`Present(1, 0)` paces the loop to the refresh rate, so `grab()` returning
`false` does not spin. While the window is minimized or occluded nothing is
drawn, and the loop keeps capturing and detecting, paced by `grab()`'s wait.
Stopped and minimized, it sleeps 10 ms per iteration.

A separate capture thread would only be worth adding if inference makes the
UI sluggish. The average inference time under the Preset row shows when that
is the case.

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

## Windows CI

`.github/workflows/windows.yml` runs on every push (except README-only changes)
and on demand, on a GitHub-hosted `windows-latest` runner:

1. Builds everything with MSVC and vcpkg, against the DirectML build of ONNX
   Runtime 1.24.4 with `DirectML.dll` 1.15.4, both from nuget.org.
2. Runs `app_core_test`.
3. Smoke run: `force_app.exe --preset a-squares --capture --exit-after 8` with
   the test models, twice: `--device gpu` and `--device cpu`. That opens the
   window, creates the Direct3D 11 device (runners have no GPU, so it renders
   in software), runs a model build on the worker thread and the capture →
   detect → draw loop, and exits. If Desktop Duplication does not work on the
   runner's display, the summary line says so and the step still passes; a
   crash or a hang fails it. A *device* annotation for each run gives the
   build's GPU, the provider the model loaded with and, when the GPU did not
   start, ONNX Runtime's reason. The runner has no GPU, so the GPU run is
   expected to fall back to the CPU.
4. Uploads `force-app-windows-x64` (kept 7 days): `force_app.exe`, the DLLs it
   needs (`DirectML.dll` included), its `fonts` folder, and the test models.

Each step's result also appears as an annotation on the commit's check, and a
failure adds the failing lines.

The first run builds OpenCV and the other vcpkg packages from source, which
takes an hour and a half or more. Later runs are meant to reuse vcpkg's binary
cache from the Actions cache. Until this was fixed, none did: the very first
run failed before configuring and still saved its empty cache, every later
run found that cache under the same key, and a cache is never saved over an
exact hit, so each one rebuilt OpenCV (about 95 minutes each). The cache now
uses a new key and is saved only after a configure that finished. The first
run with the fix (`af7cb8e`) built everything again, in 38 minutes this time
(runners vary), and saved the cache. The next run (`1c5b10e`) restored it:
configuring took 46 seconds and the whole run 2 minutes 12 seconds. The repository is private, so runs use the account's GitHub
Actions minutes, and Windows minutes count double: a 95-minute run uses about
190.

To use the uploaded build on a Windows machine:

- Download it from the run's page (Actions → windows → the run → Artifacts)
  and unzip it.
- Install the Microsoft Visual C++ 2015–2022 Redistributable (x64) if the
  machine does not have it.
- `force_app.exe --models test-data\models.json --presets test-data\presets.json --preset a-squares --capture`
  checks the plumbing. The test models ignore the pixels and always report the
  same boxes.
- For a real model, write a `models.json` for it (format in force-2's README).
- It is the DirectML build: on an AMD, Intel or NVIDIA GPU with a DirectX 12
  driver, the Device row offers **GPU (DirectML)**, chosen by default. Nothing
  else needs installing for it.
- For CUDA instead, build against a CUDA package of ONNX Runtime (see
  [Requirements](#requirements)); that has not been tried.

## What was checked, and what needs a Windows run

Checked in a Linux environment (no Windows, no GPU, no display):

- `app_core_test`: **321 checks pass**, built with `-Wall -Wextra -Wpedantic`
  and no warnings, and again under ThreadSanitizer with no reports. They pass
  against ONNX Runtime 1.32.0 (CPU), 1.24.4 (CPU), and 1.24.4's CUDA
  libraries with no GPU (CUDA fails to load, and the CPU fallback is used).
  It runs force-2's real `OnnxDetector` and `ModelSwitcher` on
  synthetic models:
  - model swaps, same-model and cross-model presets, failed builds (model and
    preset) that keep the current model, latest-wins and cancel, destroying the
    session during a build;
  - live target classes and the `(edited)` state, registry reload;
  - the status fields and log line, the screen-to-frame conversion, the
    window/region overlap test, the capture state (running, idle, interrupted,
    recovered);
  - **Copy as preset** JSON loading back through force-2's `load_presets()` and
    applying; snapshot JSON parsed back with `cv::FileStorage`;
  - stretch factors (stretched and black bars), the FOV region and radius,
    the target chosen in screen pixels (where stretching changes which
    detection is nearest), and `force-app.json` read back, with its errors;
  - the device switch: the running model rebuilt on the other device with its
    preset, classes and settings kept, the rebuild cancelled by switching
    back, a pending model moved to the new device, `"dml"` accepted by
    force-2's registry and detector (falling back to the CPU when the provider
    is missing), and the device in `force-app.json`.
- Windows cross-compile (MinGW-w64, `-Wall -Wextra -Wpedantic`; the device
  switch's sources also against the DirectML package's 1.24.4 headers): CMake
  configures the full Windows build (force, force-2, ImGui fetched, the app)
  and every object compiles with no warnings: the app's sources, force's
  `capture.cpp`, force-2's sources, ImGui and its Win32/DX11 backends. The link
  was attempted against stand-in OpenCV and ONNX Runtime libraries (no Windows
  builds of those are available here). Its only unresolved symbols were
  OpenCV's and ONNX Runtime's. All Direct3D 11, DXGI, DWM and Win32 symbols
  resolved. The MinGW headers differ from the Windows SDK's that MSVC uses:
  the SDK's `rpcndr.h` defines `small` as `char`, MinGW's does not, and a
  `font_size::small` broke the MSVC build of `4f66523` although every check
  here passed. The sources are now also compiled with `-Dsmall=char`, which
  rejects that code. They are also compiled with `-Wshadow=local`, the
  closest GCC check to MSVC's C4456 (a local hiding another), which MSVC
  reported once in `af7cb8e`.
- The window, rendered with `ui_shot` at scale 1 and 1.5 and looked at. That
  found layout bugs since fixed: the Active model table's value column shrank
  to one character, and three lines of text ran past the panel's edge.
- The black-and-silver look and its fonts, rendered the same way, running and
  stopped, at 1400×860 and 1400×1300: no clipped text, the slider handles
  stay clear of their values, the header and preview rows line up. Like the
  rest of the window, it has not been seen on Windows yet (the smoke run's
  `fonts` annotation will say which fonts the Windows build loaded).
- The FOV and Resolution sections, rendered the same way: no stretch, a
  1440x1080 game stretched, a 1280x960 game with black bars, and a preset
  whose `max_distance` sets the FOV. The map's drag, through ImGui's real
  input path (`ui_shot --drag`): 30 px up grew the circle from 320 to 491 px,
  25 px down shrank it to 178 px, and the capture region followed.
- The condensed panel (Advanced and Log folded, the classes dropdown, the copy
  and reload icons), rendered the same way: folded, with Advanced opened, with
  the classes dropdown open and with the copy box open (each opened by a click
  through `ui_shot --drag x,y,0`), and with a stretched game.
- The Device row, rendered the same way: a CPU-only build (greyed out on CPU,
  with the no-GPU line), a CUDA build on a machine with no GPU (GPU chosen,
  the fallback to the CPU and the yellow line), and a click on GPU from a CPU
  start (`ui_shot --drag`), which rebuilt the model on the worker thread and
  kept the preset. *GPU (DirectML)* itself cannot be rendered here: DirectML
  runs only on Windows.

The Actions run for `4f66523` (the black-and-silver look) failed to compile
`main.cpp` because of that `small` macro. Its *Report failures* step also
stopped at the first log without an error line (the shell runs with
`pipefail`), so the error was not annotated; it now reports every log (tried
here with the same shell flags).

Checked on GitHub Actions (`windows-latest`, no GPU, no one watching the
screen), on `af7cb8e` (the new look, the FOV circle and resolutions, the
condensed panel, and the fixes above):

- MSVC Release build of everything, linked against vcpkg's OpenCV, spdlog and
  imgui and ONNX Runtime 1.32.0 (CPU): exit 0, with one compiler warning line,
  C4456 (`gap` in the preview's label drawing hid another `gap`). After the
  rename, the run on `1c5b10e` built with **no compiler warning lines**, and
  its tests, fonts and smoke run passed the same way (`468 loop iterations,
  348 frames captured, 348 processed`). The ONNX Runtime DLLs were copied
  next to the executable.
- `app_core_test` passes under MSVC.
- Smoke run, `force_app.exe --preset a-squares --capture --exit-after 8` with
  the test data: the app opened its window, created its Direct3D 11 device and
  swap chain, loaded the bundled Inter, Inter SemiBold and Anton fonts from
  its `fonts` folder, captured through Desktop Duplication and ran the
  detector on every captured frame, then exited with code 0. Its summary line:
  `force-app ran 8.0 s: 390 loop iterations, 315 frames captured, 315
  processed; model 'game_a'; preset a-squares; FOV 150 px; capture running;
  last result 2 detections, a target`. The preset's `max_distance` set the
  FOV, and the capture followed it. Nothing in this run says how the app
  looks or behaves with input.

On `f78cb0b` (the Device switch, built against the DirectML build of ONNX
Runtime 1.24.4), the run took 2 minutes 22 seconds with the vcpkg cache:

- MSVC build with **no compiler warning lines**; `app_core_test` passes.
  `DirectML.dll` and the ONNX Runtime DLLs were copied next to the
  executable and packaged.
- Smoke run with `--device gpu`: the app found DirectML in the build, tried
  it, and ONNX Runtime refused the runner (`No devices detected that match
  the filter criteria`: the runner has no GPU). The model loaded on the CPU
  and the run went on: `472 loop iterations, 340 frames captured, 340
  processed`, exit 0. This checks the fallback, not DirectML on a GPU.
- Smoke run with `--device cpu`: loaded on the CPU, `485 loop iterations, 285
  frames captured, 285 processed`, exit 0.

Not run anywhere yet; these need a Windows PC with a DirectX 12 GPU:

- The UI as a person sees and uses it: layout, the controls, DPI scaling and
  moving between monitors, dragging the window.
- Resizing, the preview with a real game, the overlap warning on screen.
- Dragging the FOV map with a real mouse, and a real stretched game: whether
  Desktop Duplication then delivers the game's resolution, as expected here,
  and how force and the app follow the desktop's size change.
- `set_region()` while capturing, the static-screen path, and the pacing on a
  real display (8 ms `grab()` wait + vsync).
- Capture access loss and recovery (resolution change, UAC, full-screen apps)
  and how the status line shows it.
- The model on a real GPU: DirectML (AMD, Intel or NVIDIA) or CUDA, the
  Device switch while capturing, and build and inference times on a GPU.

## Notes

- force reports lost capture access only through its log. The app watches
  force's log messages (`log_buffer.cpp`) to show it, so a change to that
  wording in force would silently disable the *interrupted* status. A small
  status accessor on `ScreenCapture` (for example the last error and whether
  it is reinitializing) would remove that dependence. That is a change to
  force, proposed separately and not made here.
- Peak memory during a switch is two models: the current one stays loaded
  until the new one is swapped in.
