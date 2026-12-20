#pragma once

#include "log_buffer.hpp"

#include <optional>
#include <string>

// What the capture is doing, from what the app can observe of it: whether a
// ScreenCapture exists, when it delivered frames, and the capture problem
// force last logged (see LogBuffer). force has no status accessor, so this is
// all there is.
struct CaptureStatus {
    enum class State {
        stopped,      // no ScreenCapture
        starting,     // started, no frame and no problem yet
        interrupted,  // force logged a problem since the last frame (or the start)
                      // and has not logged a recovery; it retries by itself
        idle,         // no new frame for a while: nothing changed in the region (normal)
        running,      // frames arriving
    };

    State state = State::stopped;
    double seconds = 0.0;  // interrupted: since the problem; idle: since the last frame
    std::string issue;     // interrupted: force's message
};

// `started`: when the current ScreenCapture was created. `last_frame`: when
// it last delivered a frame. `issue`: LogBuffer::capture_issue(). A frame or
// a logged recovery after the problem ends an interruption.
CaptureStatus capture_status(bool capturing, LogBuffer::Clock::time_point started,
                             std::optional<LogBuffer::Clock::time_point> last_frame,
                             const std::optional<LogBuffer::CaptureIssue>& issue,
                             LogBuffer::Clock::time_point now, double idle_after_s = 1.0);

// "stopped", "starting", "running", "idle for 5 s",
// "interrupted 3 s ago: <force's message>".
std::string to_string(const CaptureStatus& status);
