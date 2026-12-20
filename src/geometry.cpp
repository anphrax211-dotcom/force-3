#include "geometry.hpp"

#include <algorithm>

bool operator==(const ScreenRegion& lhs, const ScreenRegion& rhs) {
    return lhs.top == rhs.top && lhs.left == rhs.left && lhs.width == rhs.width &&
           lhs.height == rhs.height;
}

bool operator!=(const ScreenRegion& lhs, const ScreenRegion& rhs) { return !(lhs == rhs); }

bool overlaps(const ScreenRegion& a, const ScreenRegion& b) {
    if (a.width <= 0 || a.height <= 0 || b.width <= 0 || b.height <= 0) {
        return false;
    }
    return a.left < b.left + b.width && b.left < a.left + a.width && a.top < b.top + b.height &&
           b.top < a.top + a.height;
}

cv::Point screen_to_frame(cv::Point screen, const ScreenRegion& region) {
    return {screen.x - region.left, screen.y - region.top};
}

cv::Point frame_to_screen(cv::Point frame, const ScreenRegion& region) {
    return {frame.x + region.left, frame.y + region.top};
}

int effective_max_distance(int max_distance, cv::Size frame) {
    if (max_distance >= 0) {
        return max_distance;
    }
    return std::min(frame.width, frame.height) / 2;
}

namespace {

// Places a span of `length` centered on `center` inside [0, limit).
void place(int center, int length, int limit, int& start, int& out_length) {
    out_length = std::max(0, std::min(length, limit));
    start = center - out_length / 2;
    start = std::max(0, std::min(start, limit - out_length));
}

}  // namespace

ScreenRegion centered_region(cv::Point center, cv::Size size, cv::Size desktop) {
    ScreenRegion region;
    place(center.x, size.width, desktop.width, region.left, region.width);
    place(center.y, size.height, desktop.height, region.top, region.height);
    return region;
}

PreviewLayout fit_preview(cv::Size frame, cv::Size2f available, float max_scale) {
    PreviewLayout layout;
    if (frame.width <= 0 || frame.height <= 0 || available.width <= 0.0f ||
        available.height <= 0.0f) {
        layout.scale = 0.0f;
        return layout;
    }
    layout.scale = std::min({available.width / static_cast<float>(frame.width),
                             available.height / static_cast<float>(frame.height), max_scale});
    layout.size = cv::Size2f(static_cast<float>(frame.width) * layout.scale,
                             static_cast<float>(frame.height) * layout.scale);
    layout.origin = cv::Point2f((available.width - layout.size.width) * 0.5f, 0.0f);
    return layout;
}
