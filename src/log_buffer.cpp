#include "log_buffer.hpp"

#include <ctime>

namespace {

constexpr const char* kCapturePrefix = "ScreenCapture:";
constexpr const char* kCaptureRecovered = "ScreenCapture: Desktop Duplication recovered";

bool starts_with(const std::string& text, const char* prefix) {
    return text.rfind(prefix, 0) == 0;
}

std::string clock_time(spdlog::log_clock::time_point time) {
    const std::time_t seconds = spdlog::log_clock::to_time_t(time);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif
    char text[16];
    const std::size_t length = std::strftime(text, sizeof(text), "%H:%M:%S", &local);
    return std::string(text, length);
}

}  // namespace

LogBuffer::LogBuffer(std::size_t capacity) : capacity_(capacity == 0 ? 1 : capacity) {}

std::vector<LogBuffer::Entry> LogBuffer::entries() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::vector<Entry>(entries_.begin(), entries_.end());
}

std::optional<LogBuffer::CaptureIssue> LogBuffer::capture_issue() {
    std::lock_guard<std::mutex> lock(mutex_);
    return capture_issue_;
}

std::uint64_t LogBuffer::received() {
    std::lock_guard<std::mutex> lock(mutex_);
    return received_;
}

// Called by base_sink with mutex_ held.
void LogBuffer::sink_it_(const spdlog::details::log_msg& msg) {
    Entry entry;
    entry.level = msg.level;
    entry.time = clock_time(msg.time);
    entry.text.assign(msg.payload.data(), msg.payload.size());

    if (starts_with(entry.text, kCapturePrefix)) {
        if (msg.level >= spdlog::level::warn) {
            capture_issue_ = CaptureIssue{entry.text, Clock::now(), false};
        } else if (starts_with(entry.text, kCaptureRecovered) && capture_issue_) {
            capture_issue_->recovered = true;
        }
    }

    entries_.push_back(std::move(entry));
    while (entries_.size() > capacity_) {
        entries_.pop_front();
    }
    ++received_;
}
