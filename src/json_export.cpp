#include "json_export.hpp"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <utility>

namespace {

std::string number(double value) {
    if (!std::isfinite(value)) {
        return "0";
    }
    char text[32];
    std::snprintf(text, sizeof(text), "%.4g", value);
    return text;
}

std::string point(cv::Point p) {
    return "[" + std::to_string(p.x) + ", " + std::to_string(p.y) + "]";
}

std::string region_object(int top, int left, int width, int height) {
    return "{ \"top\": " + std::to_string(top) + ", \"left\": " + std::to_string(left) +
           ", \"width\": " + std::to_string(width) + ", \"height\": " + std::to_string(height) +
           " }";
}

bool unique_name(const std::vector<std::string>& names, std::size_t id) {
    if (id >= names.size() || names[id].empty()) {
        return false;
    }
    for (std::size_t other = 0; other < names.size(); ++other) {
        if (other != id && names[other] == names[id]) {
            return false;
        }
    }
    return true;
}

std::string detection_json(const Detection& detection, const SnapshotInfo& info) {
    std::string out = "{ \"class_id\": " + std::to_string(detection.class_id);
    if (detection.class_id >= 0 &&
        static_cast<std::size_t>(detection.class_id) < info.class_names.size()) {
        out += ", \"class\": " +
               json_quote(info.class_names[static_cast<std::size_t>(detection.class_id)]);
    }
    const cv::Rect& box = detection.bbox;
    out += ", \"confidence\": " + number(detection.confidence) + ", \"box\": [" +
           std::to_string(box.x) + ", " + std::to_string(box.y) + ", " +
           std::to_string(box.width) + ", " + std::to_string(box.height) +
           "], \"center\": " + point(detection.center) +
           ", \"center_screen\": " + point(frame_to_screen(detection.center, info.region)) + " }";
    return out;
}

}  // namespace

std::string json_quote(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                // Other control characters have no short escape; \u is not
                // read everywhere, so they are dropped.
                if (static_cast<unsigned char>(c) >= 0x20) {
                    out += c;
                }
        }
    }
    return out + "\"";
}

Preset make_preset(std::string name, std::string model_id, const Tuning& tuning,
                   const ClassFilter& classes, const std::vector<std::string>& class_names,
                   bool by_name, const std::optional<ScreenRegion>& region) {
    Preset preset;
    preset.name = std::move(name);
    preset.model_id = std::move(model_id);
    if (!classes.all()) {
        std::vector<TargetClass> targets;
        for (const int id : classes.ids()) {
            TargetClass target;
            if (by_name && unique_name(class_names, static_cast<std::size_t>(id))) {
                target.name = class_names[static_cast<std::size_t>(id)];
            } else {
                target.id = id;
            }
            targets.push_back(std::move(target));
        }
        preset.target_classes = std::move(targets);
    }
    preset.conf = tuning.conf;
    preset.iou = tuning.iou;
    preset.max_distance = tuning.max_distance;
    if (region) {
        preset.region = PresetRegion{region->top, region->left, region->width, region->height};
    }
    return preset;
}

std::string to_json(const Preset& preset) {
    std::string out = "{ \"name\": " + json_quote(preset.name) +
                      ", \"model_id\": " + json_quote(preset.model_id);
    if (preset.target_classes) {
        out += ", \"target_classes\": [";
        bool first = true;
        for (const TargetClass& target : *preset.target_classes) {
            out += first ? "" : ", ";
            out += target.name.empty() ? std::to_string(target.id) : json_quote(target.name);
            first = false;
        }
        out += "]";
    }
    if (preset.conf) {
        out += ", \"conf\": " + number(*preset.conf);
    }
    if (preset.iou) {
        out += ", \"iou\": " + number(*preset.iou);
    }
    if (preset.max_distance) {
        out += ", \"max_distance\": " + std::to_string(*preset.max_distance);
    }
    if (preset.region) {
        out += ", \"region\": " + region_object(preset.region->top, preset.region->left,
                                                 preset.region->width, preset.region->height);
    }
    return out + " }";
}

std::string snapshot_json(const SnapshotInfo& info, const FrameResult& result) {
    std::string out = "{\n";
    out += "  \"time\": " + json_quote(info.time) + ",\n";
    out += "  \"image\": " + json_quote(info.image) + ",\n";
    out += "  \"region\": " + region_object(info.region.top, info.region.left, info.region.width,
                                            info.region.height) + ",\n";
    if (!info.model_id.empty()) {
        out += "  \"model\": { \"id\": " + json_quote(info.model_id) +
               ", \"path\": " + json_quote(info.model_path) + " },\n";
    }
    if (!info.preset.empty()) {
        out += "  \"preset\": " + json_quote(info.preset) + ",\n";
    }
    out += "  \"conf\": " + number(info.tuning.conf) + ",\n";
    out += "  \"iou\": " + number(info.tuning.iou) + ",\n";
    out += "  \"max_distance\": " + std::to_string(info.tuning.max_distance) + ",\n";
    out += "  \"ran\": " + std::string(result.ran ? "true" : "false") + ",\n";
    if (result.ran) {
        out += "  \"radius\": " + std::to_string(result.max_distance) + ",\n";
        out += "  \"inference_ms\": " + number(result.inference_ms) + ",\n";
    }
    out += "  \"reference\": " + point(result.reference) + ",\n";
    out += "  \"reference_screen\": " + point(info.reference_screen) + ",\n";
    out += "  \"detections\": [";
    for (std::size_t i = 0; i < result.detections.size(); ++i) {
        out += i == 0 ? "\n    " : ",\n    ";
        out += detection_json(result.detections[i], info);
    }
    out += result.detections.empty() ? "]" : "\n  ]";
    if (result.target) {
        out += ",\n  \"target\": " + detection_json(*result.target, info);
    }
    return out + "\n}\n";
}
