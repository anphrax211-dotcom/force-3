#pragma once

// JSON the app writes: a preset made from the current settings, to paste
// into presets.json, and the description saved with a snapshot. Nothing here
// depends on Windows.
//
// No `null` and no \uXXXX escapes, which some OpenCV versions' JSON readers
// reject: absent values are left out, and non-ASCII text is raw UTF-8.

#include "geometry.hpp"
#include "session.hpp"

#include "model_registry.hpp"

#include <opencv2/core.hpp>

#include <optional>
#include <string>
#include <vector>

// A JSON string literal, quotes included.
std::string json_quote(const std::string& text);

// A preset holding the current settings. Each class in `classes` is given
// by name when `by_name` is set and `class_names` has a unique, non-empty
// name for it, else by id. ClassFilter() (every class) leaves target_classes
// out. conf, iou and max_distance are always set; region when given.
Preset make_preset(std::string name, std::string model_id, const Tuning& tuning,
                   const ClassFilter& classes, const std::vector<std::string>& class_names,
                   bool by_name, const std::optional<ScreenRegion>& region);

// One "presets" list entry of presets.json, on one line.
std::string to_json(const Preset& preset);

// What a snapshot records besides the FrameResult.
struct SnapshotInfo {
    std::string time;   // local time, "YYYY-MM-DD HH:MM:SS"
    std::string image;  // the PNG's file name
    ScreenRegion region;  // where the frame was captured
    cv::Point reference_screen;
    std::string model_id;  // empty: no model
    std::string model_path;
    std::string preset;  // empty: none
    Tuning tuning;
    // Names for the result's class ids. Empty when the result came from a
    // model that is no longer active.
    std::vector<std::string> class_names;
};

// The snapshot's JSON file: the settings, then every detection and the
// target in frame coordinates (with screen coordinates for the centers).
std::string snapshot_json(const SnapshotInfo& info, const FrameResult& result);

// The app's display settings (force-app.json), e.g.
//   { "screen": [1920, 1080], "game": [1440, 1080], "scaling": "stretched" }
// "game" is left out when the game runs at the screen's resolution.
std::string to_json(const Resolution& resolution);
// Reads what to_json(Resolution) writes. Throws std::runtime_error, naming the
// field, for malformed JSON, a size outside 1..16384, or an unknown scaling.
Resolution resolution_from_json(const std::string& text);

// Everything force-app.json holds: the display settings and, once chosen in
// the app, where models run, e.g.
//   { "screen": [1920, 1080], "scaling": "stretched", "device": "gpu" }
struct AppSettings {
    Resolution resolution;
    std::string device;  // "cpu", "gpu", or empty: not chosen yet
};
// to_json(Resolution) plus "device" when it is set.
std::string to_json(const AppSettings& settings);
// Reads what to_json(AppSettings) writes, and files without "device". Throws
// as resolution_from_json() does, and for a device other than "cpu" or "gpu".
AppSettings settings_from_json(const std::string& text);
