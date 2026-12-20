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
