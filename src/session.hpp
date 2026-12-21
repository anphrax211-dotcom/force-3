#pragma once

#include "geometry.hpp"

#include "detection_params.hpp"
#include "detector.hpp"
#include "model_registry.hpp"
#include "model_switcher.hpp"
#include "types.hpp"

#include <opencv2/core.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// Detection settings the UI edits directly. Applying a preset sets the fields
// the preset has; they stay editable afterwards.
struct Tuning {
    float conf = 0.25f;
    float iou = 0.45f;
    // Screen pixels (see Stretch). -1: half the shorter side of the frame.
    int max_distance = -1;
};

bool operator==(const Tuning& lhs, const Tuning& rhs);
bool operator!=(const Tuning& lhs, const Tuning& rhs);

// One process() call's output.
struct FrameResult {
    bool ran = false;  // false when no model is loaded or the frame is empty
    std::vector<Detection> detections;  // frame coordinates, most confident first
    std::optional<Detection> target;
    cv::Point reference;  // where targets are measured from, frame coordinates
    int max_distance = 0;  // the radius used, in screen pixels
    Stretch stretch;       // screen pixels per frame pixel, for the distances
    double inference_ms = 0.0;

    // What produced it; see DetectionSession::is_current().
    std::uint64_t model_generation = 0;
    std::uint64_t settings_version = 0;
    Tuning tuning;
};

// force-2's select_target(), with distances measured in screen pixels: each
// center and `reference` (frame coordinates) are scaled by `stretch` and
// rounded to the nearest pixel first. The detection returned is the
// unscaled one. With a 1 x 1 stretch, exactly select_target().
std::optional<Detection> select_target_on_screen(const std::vector<Detection>& detections,
                                                 cv::Point reference, int max_distance,
                                                 Stretch stretch);

// The active model's fields, as the status line and the log line show them.
struct ActiveFields {
    std::string id;
    std::string name;
    std::string path;
    std::string input;     // effective input size, plus the requested one if different
    std::string provider;  // OnnxDetector::provider(), plus the requested device
    int class_count = 0;
    std::string names_source;  // given, metadata, generated or partial
    std::string preset;        // "none" without one
    std::string targets;       // "all", or the allowed classes
    std::string thresholds;    // conf, iou and max_distance
    double build_ms = 0.0;
};

// Model and preset state for the app. It owns the active model, has
// ModelSwitcher's worker thread build the others, and swaps them in between
// frames, in poll().
//
// Not thread-safe: call every method from the thread that runs inference
// (the app's UI thread). Since that thread also performs the swap, no infer()
// can be running on a model while it is replaced.
class DetectionSession {
public:
    using Clock = std::chrono::steady_clock;

    struct Pending {
        std::string what;  // e.g. "preset 'b-green' (model 'game_b')"
        Clock::time_point since;
        // What was asked for, before device(): built again if it changes.
        ModelEntry entry;
        std::optional<Preset> preset;
        // A rebuild of the running model on another device: the preset, the
        // classes and the tuning stay as they are when it is swapped in.
        bool device_rebuild = false;
    };

    DetectionSession(std::vector<ModelEntry> models, std::vector<Preset> presets);

    const std::vector<ModelEntry>& models() const { return models_; }
    const std::vector<Preset>& presets() const { return presets_; }

    // Replaces the model and preset lists, e.g. with a reloaded models.json
    // and presets.json. The active model, its preset and a pending build are
    // kept as they are: they hold copies of their entries.
    void replace_registry(std::vector<ModelEntry> models, std::vector<Preset> presets);

    // Runs model `id` without a preset: every class, the current tuning.
    // Another model is built on the worker thread and swapped in by a later
    // poll(), the current one running meanwhile. Selecting the model already
    // running drops its preset at once, with no build. Either way, a switch
    // still pending is dropped: the latest selection wins.
    void select_model(const std::string& id);

    // Applies preset `name`. For the model already running it applies at
    // once, with no build. For another model, that model is built on the
    // worker thread and the preset is applied together with it when poll()
    // swaps it in. A switch still pending is dropped either way.
    void select_preset(const std::string& name);

    // Runs every model built from now on on `device` ("cpu", "cuda" or
    // "dml", as OnnxDetector takes it) instead of its models.json device;
    // nullopt goes back to models.json's. The model running is built again on
    // the worker thread and swapped in by a later poll(), keeping its preset,
    // classes and tuning; a switch still pending is built again on the new
    // device instead. Nothing is built when the device stays the same.
    void set_device(std::optional<std::string> device);
    const std::optional<std::string>& device() const { return device_; }

    // The frame boundary. If a build has finished, swaps its model in and
    // applies its preset (or none), logging the active-model line, and
    // returns true. A failed build leaves the current model and preset
    // running, sets last_error() and returns false.
    bool poll();

    // Runs the active model on `frame` and selects the detection nearest to
    // `reference`, which must be in frame coordinates (see screen_to_frame()).
    // Distances, max_distance included, are in screen pixels: frame pixels
    // scaled by `stretch` (select_target_on_screen()). An automatic
    // max_distance is half the shorter side of the frame as the screen shows it.
    FrameResult process(const cv::Mat& frame, cv::Point reference, Stretch stretch = Stretch{});

    // Whether `result` reflects the current model, preset and tuning. If not,
    // a frame that has not changed should be processed again.
    bool is_current(const FrameResult& result) const;

    Tuning& tuning() { return tuning_; }
    const Tuning& tuning() const { return tuning_; }

    // Reports only these classes of the active model from the next
    // process() on; ClassFilter() reports every class. The preset stays
    // (see preset_modified()); the next model swap replaces the classes with
    // its preset's, or every class.
    void set_target_classes(ClassFilter classes);

    // Whether the classes or the tuning differ from what the current preset
    // set: edited since it was applied. False without a preset.
    bool preset_modified() const;

    // The region of the last preset applied that had one, handed out once.
    std::optional<ScreenRegion> take_region_request();

    const ActiveModel* active() const { return active_.get(); }
    const std::optional<Preset>& preset() const { return preset_; }
    const ClassFilter& classes() const { return classes_; }
    // Bumped by every model swap.
    std::uint64_t model_generation() const { return generation_; }

    // The switch the worker is building, until poll() takes it or a newer
    // selection drops it.
    const std::optional<Pending>& pending() const { return pending_; }

    // The last failure: a build, an unknown target class, an inference error.
    // Cleared by the next selection or clear_error().
    const std::string& last_error() const { return last_error_; }
    void clear_error() { last_error_.clear(); }

    std::optional<ActiveFields> active_fields() const;
    // ActiveFields on one line, as logged at every change.
    std::string describe() const;

private:
    void request(const ModelEntry& entry, std::optional<Preset> preset, std::string what,
                 bool device_rebuild = false);
    // For a selection that applies to the running model at once: drops a
    // pending switch to another model. A rebuild of the running model on
    // another device stays: what is applied now carries over to it.
    void drop_pending(const std::string& replaced_by);
    // `entry` as it is built: with device() in place of its own device.
    ModelEntry with_device(ModelEntry entry) const;
    void apply_preset(const Preset& preset, ClassFilter classes);
    void clear_preset();
    void log_active(const std::string& event, const std::string& previous) const;
    void set_error(std::string message);

    std::vector<ModelEntry> models_;
    std::vector<Preset> presets_;

    std::unique_ptr<ActiveModel> active_;
    std::optional<Preset> preset_;
    ClassFilter classes_;
    ClassFilter preset_classes_;  // what the preset set, for preset_modified()
    Tuning tuning_;
    std::optional<ScreenRegion> region_request_;
    std::uint64_t generation_ = 0;
    std::uint64_t settings_version_ = 0;  // bumped when the preset or classes change

    std::optional<Pending> pending_;
    std::string last_error_;
    std::optional<std::string> device_;

    // Last: destroyed first, so its worker is joined while active_ exists.
    ModelSwitcher switcher_;
};
