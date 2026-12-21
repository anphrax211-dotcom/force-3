#include "session.hpp"

#include <spdlog/fmt/fmt.h>
#include <spdlog/spdlog.h>

#include <cmath>
#include <cstddef>
#include <exception>
#include <utility>

namespace {

bool same_model(const ModelEntry& lhs, const ModelEntry& rhs) {
    return lhs.id == rhs.id && lhs.path == rhs.path;
}

std::string quoted(const std::string& text) { return "'" + text + "'"; }

// A device for the log and the pending line.
std::string device_text(const std::optional<std::string>& device) {
    if (!device) {
        return "models.json's device";
    }
    if (*device == "cpu") {
        return "the CPU";
    }
    if (*device == "dml") {
        return "DirectML";
    }
    if (*device == "cuda") {
        return "CUDA";
    }
    return *device;
}

}  // namespace

bool operator==(const Tuning& lhs, const Tuning& rhs) {
    return lhs.conf == rhs.conf && lhs.iou == rhs.iou && lhs.max_distance == rhs.max_distance;
}

bool operator!=(const Tuning& lhs, const Tuning& rhs) { return !(lhs == rhs); }

DetectionSession::DetectionSession(std::vector<ModelEntry> models, std::vector<Preset> presets)
    : models_(std::move(models)), presets_(std::move(presets)) {}

void DetectionSession::replace_registry(std::vector<ModelEntry> models,
                                        std::vector<Preset> presets) {
    models_ = std::move(models);
    presets_ = std::move(presets);
    spdlog::info("registry: {} models, {} presets", models_.size(), presets_.size());
}

void DetectionSession::set_target_classes(ClassFilter classes) {
    if (classes.ids() == classes_.ids()) {
        return;
    }
    classes_ = std::move(classes);
    ++settings_version_;
    spdlog::info("targets: {}",
                 ::describe(classes_, active_ ? active_->detector->class_names()
                                              : std::vector<std::string>()));  // model_registry.hpp
}

bool DetectionSession::preset_modified() const {
    if (!preset_) {
        return false;
    }
    return classes_.ids() != preset_classes_.ids() ||
           (preset_->conf && *preset_->conf != tuning_.conf) ||
           (preset_->iou && *preset_->iou != tuning_.iou) ||
           (preset_->max_distance && *preset_->max_distance != tuning_.max_distance);
}

void DetectionSession::select_model(const std::string& id) {
    clear_error();
    const ModelEntry* entry = find_model(models_, id);
    if (entry == nullptr) {
        set_error("no model " + quoted(id) + " in the registry");
        return;
    }
    const std::string what = "model " + quoted(id);
    if (active_ && same_model(active_->entry, *entry)) {
        drop_pending(what);
        if (preset_) {
            clear_preset();
            log_active(what + " (preset cleared)", active_->entry.id);
        }
        return;
    }
    request(*entry, std::nullopt, what);
}

void DetectionSession::select_preset(const std::string& name) {
    clear_error();
    const Preset* preset = find_preset(presets_, name);
    if (preset == nullptr) {
        set_error("no preset " + quoted(name));
        return;
    }
    // load_presets() checked that every preset's model exists.
    const ModelEntry* entry = find_model(models_, preset->model_id);
    if (entry == nullptr) {
        set_error("preset " + quoted(name) + ": no model " + quoted(preset->model_id));
        return;
    }

    if (active_ && same_model(active_->entry, *entry)) {
        drop_pending("preset " + quoted(name));
        ClassFilter classes;
        try {
            classes = resolve_target_classes(*preset, active_->detector->class_names());
        } catch (const std::exception& e) {
            set_error(std::string(e.what()) + "; keeping preset " +
                      (preset_ ? quoted(preset_->name) : "none"));
            return;
        }
        apply_preset(*preset, std::move(classes));
        log_active("preset " + quoted(name), active_->entry.id);
        return;
    }
    request(*entry, *preset,
            "preset " + quoted(name) + " (model " + quoted(preset->model_id) + ")");
}

void DetectionSession::set_device(std::optional<std::string> device) {
    if (device == device_) {
        return;
    }
    device_ = std::move(device);
    const std::string on = device_text(device_);
    spdlog::info("device: {}", on);
    if (pending_ && pending_->device_rebuild && active_ &&
        with_device(pending_->entry).device == active_->entry.device) {
        // Back to the device the running model is on: no rebuild needed.
        spdlog::info("device {} cancels the pending {}", on, pending_->what);
        switcher_.cancel();
        pending_.reset();
        return;
    }
    if (pending_) {
        // Requested for the old device: build it again on the new one.
        Pending pending = *pending_;
        request(pending.entry, pending.preset, pending.what, pending.device_rebuild);
        return;
    }
    if (!active_) {
        return;
    }
    // models.json's entry, for going back to its device; the running copy if
    // a reload has dropped it.
    const ModelEntry* listed = find_model(models_, active_->entry.id);
    const ModelEntry base =
        listed && same_model(*listed, active_->entry) ? *listed : active_->entry;
    if (with_device(base).device == active_->entry.device) {
        return;
    }
    request(base, std::nullopt, "model " + quoted(base.id) + " on " + on, true);
}

bool DetectionSession::poll() {
    std::optional<SwitchResult> result = switcher_.take_result();
    if (!result) {
        return false;
    }
    const std::string what = pending_ ? pending_->what : "model " + quoted(result->model_id);
    const bool keep_settings = pending_ && pending_->device_rebuild;
    pending_.reset();

    if (!result->model) {
        set_error(what + " failed: " + result->error +
                  (active_ ? "; still running " + quoted(active_->entry.id) : ""));
        return false;
    }

    const std::string previous = active_ ? active_->entry.id : std::string();
    // Nothing else holds the current model: this thread is between frames.
    switcher_.retire(std::exchange(active_, std::move(result->model)));
    ++generation_;
    if (keep_settings) {
        // The same model on another device: its class ids still hold.
    } else if (result->preset) {
        apply_preset(*result->preset, std::move(result->classes));
    } else {
        clear_preset();
    }
    log_active(what, previous);
    return true;
}

std::optional<Detection> select_target_on_screen(const std::vector<Detection>& detections,
                                                 cv::Point reference, int max_distance,
                                                 Stretch stretch) {
    if (stretch.identity()) {
        return OnnxDetector::select_target(detections, reference, max_distance);
    }
    const auto to_screen = [&](cv::Point point) {
        return cv::Point(static_cast<int>(std::lround(point.x * stretch.x)),
                         static_cast<int>(std::lround(point.y * stretch.y)));
    };
    std::vector<Detection> scaled = detections;
    for (Detection& detection : scaled) {
        detection.center = to_screen(detection.center);
    }
    const std::optional<Detection> best =
        OnnxDetector::select_target(scaled, to_screen(reference), max_distance);
    if (!best) {
        return std::nullopt;
    }
    // select_target() returns the earliest of equally near detections, so the
    // first one at its center is the one it chose.
    for (std::size_t i = 0; i < scaled.size(); ++i) {
        if (scaled[i].center == best->center) {
            return detections[i];
        }
    }
    return std::nullopt;
}

FrameResult DetectionSession::process(const cv::Mat& frame, cv::Point reference,
                                      Stretch stretch) {
    FrameResult result;
    result.model_generation = generation_;
    result.settings_version = settings_version_;
    result.tuning = tuning_;
    result.reference = reference;
    result.stretch = stretch;
    result.max_distance =
        effective_max_distance(tuning_.max_distance, to_screen_size(frame.size(), stretch));
    if (!active_ || frame.empty()) {
        return result;
    }

    const DetectionParams params{tuning_.conf, tuning_.iou, classes_};
    const auto start = Clock::now();
    try {
        result.detections = active_->detector->infer(frame, params);
    } catch (const std::exception& e) {
        // Thresholds out of range, or a class filter the model cannot have.
        set_error(std::string("inference: ") + e.what());
        return result;
    }
    result.inference_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    result.ran = true;
    result.target =
        select_target_on_screen(result.detections, reference, result.max_distance, stretch);
    return result;
}

bool DetectionSession::is_current(const FrameResult& result) const {
    return result.model_generation == generation_ &&
           result.settings_version == settings_version_ && result.tuning == tuning_;
}

std::optional<ScreenRegion> DetectionSession::take_region_request() {
    std::optional<ScreenRegion> region = region_request_;
    region_request_.reset();
    return region;
}

std::optional<ActiveFields> DetectionSession::active_fields() const {
    if (!active_) {
        return std::nullopt;
    }
    const OnnxDetector& detector = *active_->detector;
    const ModelEntry& entry = active_->entry;

    ActiveFields fields;
    fields.id = entry.id;
    fields.name = entry.name;
    fields.path = entry.path;
    fields.input = std::to_string(detector.input_size());
    if (detector.input_size() != entry.input_size) {
        fields.input += " (requested " + std::to_string(entry.input_size) + ")";
    }
    fields.provider = detector.provider() + " (requested " + entry.device + ")";
    fields.class_count = detector.get_class_count();
    fields.names_source = to_string(detector.class_name_source());
    fields.preset = preset_ ? preset_->name : "none";
    fields.targets = ::describe(classes_, detector.class_names());  // model_registry.hpp
    fields.thresholds = fmt::format(
        "conf {:.2f}, iou {:.2f}, max_distance {}", tuning_.conf, tuning_.iou,
        tuning_.max_distance >= 0 ? std::to_string(tuning_.max_distance) : std::string("auto"));
    fields.build_ms = active_->build_ms;
    return fields;
}

std::string DetectionSession::describe() const {
    const std::optional<ActiveFields> fields = active_fields();
    if (!fields) {
        return "no model";
    }
    return fmt::format("'{}' (\"{}\", {}) | input {} | {} | {} classes, names {} | preset {} | "
                       "targets {} | {} | built in {:.1f} ms",
                       fields->id, fields->name, fields->path, fields->input, fields->provider,
                       fields->class_count, fields->names_source, fields->preset,
                       fields->targets, fields->thresholds, fields->build_ms);
}

void DetectionSession::request(const ModelEntry& entry, std::optional<Preset> preset,
                               std::string what, bool device_rebuild) {
    if (pending_) {
        spdlog::info("{} replaces the pending {}", what, pending_->what);
    }
    const ModelEntry built = with_device(entry);
    spdlog::info("building {} on the worker thread ({})", what, built.device);
    switcher_.request({built, preset});
    pending_ = Pending{std::move(what), Clock::now(), entry, std::move(preset), device_rebuild};
}

ModelEntry DetectionSession::with_device(ModelEntry entry) const {
    if (device_) {
        entry.device = *device_;
    }
    return entry;
}

void DetectionSession::drop_pending(const std::string& replaced_by) {
    if (!pending_ || pending_->device_rebuild) {
        return;
    }
    spdlog::info("{} replaces the pending {}", replaced_by, pending_->what);
    // Without this, the older build could still land after this selection.
    switcher_.cancel();
    pending_.reset();
}

void DetectionSession::apply_preset(const Preset& preset, ClassFilter classes) {
    preset_ = preset;
    preset_classes_ = classes;
    classes_ = std::move(classes);
    if (preset.conf) {
        tuning_.conf = *preset.conf;
    }
    if (preset.iou) {
        tuning_.iou = *preset.iou;
    }
    if (preset.max_distance) {
        tuning_.max_distance = *preset.max_distance;
    }
    if (preset.region) {
        region_request_ = ScreenRegion{preset.region->top, preset.region->left,
                                       preset.region->width, preset.region->height};
    }
    ++settings_version_;
}

void DetectionSession::clear_preset() {
    preset_.reset();
    preset_classes_ = ClassFilter();
    classes_ = ClassFilter();
    ++settings_version_;
}

void DetectionSession::log_active(const std::string& event, const std::string& previous) const {
    spdlog::info("active model [{}]: {} | previous {}", event, describe(),
                 previous.empty() ? std::string("none") : quoted(previous));
}

void DetectionSession::set_error(std::string message) {
    if (message != last_error_) {
        spdlog::error("{}", message);
    }
    last_error_ = std::move(message);
}
