#include "capture_status.hpp"

#include <chrono>
#include <cstdio>

namespace {

double seconds_between(LogBuffer::Clock::time_point from, LogBuffer::Clock::time_point to) {
    return std::chrono::duration<double>(to - from).count();
}

}  // namespace

CaptureStatus capture_status(bool capturing, LogBuffer::Clock::time_point started,
                             std::optional<LogBuffer::Clock::time_point> last_frame,
                             const std::optional<LogBuffer::CaptureIssue>& issue,
                             LogBuffer::Clock::time_point now, double idle_after_s) {
    CaptureStatus status;
    if (!capturing) {
        return status;  // stopped
    }
    // A problem from an earlier capture, or one a frame has since followed,
    // is over.
    if (issue && !issue->recovered && issue->when >= started &&
        (!last_frame || issue->when > *last_frame)) {
        status.state = CaptureStatus::State::interrupted;
        status.seconds = seconds_between(issue->when, now);
        status.issue = issue->text;
        return status;
    }
    if (!last_frame) {
        status.state = CaptureStatus::State::starting;
        return status;
    }
    const double since_frame = seconds_between(*last_frame, now);
    if (since_frame > idle_after_s) {
        status.state = CaptureStatus::State::idle;
        status.seconds = since_frame;
        return status;
    }
    status.state = CaptureStatus::State::running;
    return status;
}

std::string to_string(const CaptureStatus& status) {
    char text[64];
    switch (status.state) {
        case CaptureStatus::State::stopped:
            return "stopped";
        case CaptureStatus::State::starting:
            return "starting";
        case CaptureStatus::State::running:
            return "running";
        case CaptureStatus::State::idle:
            std::snprintf(text, sizeof(text), "idle for %.0f s", status.seconds);
            return text;
        case CaptureStatus::State::interrupted:
            std::snprintf(text, sizeof(text), "interrupted %.0f s ago: ", status.seconds);
            return text + status.issue;
    }
    return "unknown";
}
