#pragma once

// Coordinate helpers shared by the app and its tests. Nothing here depends on
// Windows, so it builds and is tested on any platform.

#include <opencv2/core.hpp>

// A capture region in screen pixels, relative to the top-left corner of the
// primary monitor. Same fields, in the same order, as force's CaptureRegion
// and force-2's PresetRegion; kept separate so this header needs neither.
struct ScreenRegion {
    int top = 0;
    int left = 0;
    int width = 0;
    int height = 0;
};

bool operator==(const ScreenRegion& lhs, const ScreenRegion& rhs);
bool operator!=(const ScreenRegion& lhs, const ScreenRegion& rhs);

// Whether two rectangles share at least one pixel. An empty one overlaps
// nothing.
bool overlaps(const ScreenRegion& a, const ScreenRegion& b);

// A frame captured from `region` starts at the region's top-left corner:
// frame pixel (0, 0) is screen pixel (region.left, region.top). That holds
// when the region is clipped at the monitor's right or bottom edge too, since
// clipping only shortens the width and height.
cv::Point screen_to_frame(cv::Point screen, const ScreenRegion& region);
cv::Point frame_to_screen(cv::Point frame, const ScreenRegion& region);

// The radius select_target() is given: max_distance when it is >= 0, else
// (-1, "auto") half the shorter side of the frame.
int effective_max_distance(int max_distance, cv::Size frame);

// A region of `size` centered on `center`, moved (not shrunk) to stay inside
// a desktop of `desktop` pixels where it fits, and clipped to it where it
// does not.
ScreenRegion centered_region(cv::Point center, cv::Size size, cv::Size desktop);

// Where a frame is drawn when it is fitted into `available` (keeping its
// aspect ratio, never scaled up past `max_scale`), centered horizontally.
struct PreviewLayout {
    cv::Point2f origin;  // top-left corner of the image, relative to the area
    float scale = 1.0f;  // preview pixels per frame pixel
    cv::Size2f size;     // drawn size of the image

    cv::Point2f to_preview(cv::Point2f frame_point) const {
        return origin + frame_point * scale;
    }
};
PreviewLayout fit_preview(cv::Size frame, cv::Size2f available, float max_scale = 1.0f);
