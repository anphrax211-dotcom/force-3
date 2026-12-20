#pragma once

#include <spdlog/details/log_msg.h>
#include <spdlog/sinks/base_sink.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// An spdlog sink that keeps the latest log messages for the UI's log panel,
// and tracks what ScreenCapture last reported about losing the desktop.
//
// force reports lost access (a resolution change, the UAC secure desktop, a
// full-screen application) only through its log, and recovers by itself on
// later grab() calls, so the app reads that state from here rather than from
// ScreenCapture.
//
// Thread-safe: ModelSwitcher's worker thread and the detectors it builds log
// too. Add it to the default logger before starting any thread.
class LogBuffer final : public spdlog::sinks::base_sink<std::mutex> {
public:
    using Clock = std::chrono::steady_clock;

    struct Entry {
        spdlog::level::level_enum level = spdlog::level::info;
        std::string time;  // local time, HH:MM:SS
        std::string text;
    };

    // The last warning or error a ScreenCapture logged.
    struct CaptureIssue {
        std::string text;
        Clock::time_point when;
        // ScreenCapture logged "Desktop Duplication recovered" since. It only
        // does so after a failed reinitialization; a delivered frame newer
        // than `when` also shows the capture works again.
        bool recovered = false;
    };

    explicit LogBuffer(std::size_t capacity = 200);

    std::vector<Entry> entries();
    std::optional<CaptureIssue> capture_issue();
    // Messages received so far; grows when a new one arrives.
    std::uint64_t received();

protected:
    void sink_it_(const spdlog::details::log_msg& msg) override;
    void flush_() override {}

private:
    std::size_t capacity_;
    std::deque<Entry> entries_;
    std::optional<CaptureIssue> capture_issue_;
    std::uint64_t received_ = 0;
};
