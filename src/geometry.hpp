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

// ---- Stretched resolutions and the FOV circle ----------------------------
//
// A game can run at a lower resolution than the monitor (say 1440x1080 on a
// 1920x1080 screen), the picture scaled to fill the screen: "stretched". The
// desktop, and so the capture, is then in the game's pixels, while the player
// sees them scaled. Distances and the FOV circle are measured in screen
// pixels, as the player sees them, so the circle stays round on the screen.

// How a smaller game picture fills the screen.
enum class Scaling {
    stretched,   // scaled to the full screen, across and down separately
    black_bars,  // scaled evenly, as far as it fits; bars fill the rest
};

// The monitor's real resolution and the game's. A game size that is empty or
// equal to the screen's means no stretch.
struct Resolution {
    cv::Size screen;
    cv::Size game;
    Scaling scaling = Scaling::stretched;
};

bool operator==(const Resolution& lhs, const Resolution& rhs);
bool operator!=(const Resolution& lhs, const Resolution& rhs);

// Whether `display` scales the game: a game size set and different from the
// screen's.
bool is_scaled(const Resolution& resolution);

// Screen pixels per game pixel, across and down. 1 x 1 when not scaled.
struct Stretch {
    double x = 1.0;
    double y = 1.0;
    bool identity() const { return x == 1.0 && y == 1.0; }
};

bool operator==(const Stretch& lhs, const Stretch& rhs);
bool operator!=(const Stretch& lhs, const Stretch& rhs);

Stretch stretch_of(const Resolution& resolution);

// A size in game pixels as screen pixels, rounded.
cv::Size to_screen_size(cv::Size game, Stretch stretch);

// The largest FOV radius, in screen pixels: half the shorter side of a
// `desktop` (game pixels) as the screen shows it.
int fov_max_radius(cv::Size desktop, Stretch stretch);

// The capture region for an FOV circle of `radius` screen pixels around
// `center` (game pixels): the circle's bounding box in game pixels,
// (2 * radius / stretch.x) x (2 * radius / stretch.y), at least 1 x 1, placed
// as centered_region() does.
ScreenRegion fov_region(cv::Point center, int radius, Stretch stretch, cv::Size desktop);

// The radius of the largest circle inside `region`, in screen pixels: half
// its shorter side as the screen shows it.
int fov_radius_of(const ScreenRegion& region, Stretch stretch);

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
