#pragma once

// Widgets in the theme's style (theme.hpp), built from ImGui's public API:
// the chrome primary button, eyebrow labels, collapsible sections, pills and
// tags, callouts and the wordmark.

#include <imgui.h>

namespace ui {

// The site's .btn-chrome: a silver gradient with dark text and a soft glow
// on hover. size.x <= 0 fills the available width.
bool primary_button(const char* label, ImVec2 size = ImVec2(0.0f, 0.0f));
// .btn-danger: dark red fill, red outline, pink text.
bool danger_button(const char* label, ImVec2 size = ImVec2(0.0f, 0.0f));

// ImGui::Checkbox, light when checked (the site's accent-color #e5e5e5)
// also while hovered.
bool checkbox(const char* label, bool* value);

// Sliders with the track filled up to the value and a slim handle. Values
// are clamped to the range.
bool slider_float(const char* id, float* value, float min, float max, const char* format);
bool slider_int(const char* id, int* value, int min, int max, const char* format);

// Small uppercase letter-spaced text, as the site's .eyebrow.
void eyebrow(const char* text, const ImVec4& color);
float eyebrow_width(const char* text);

// A collapsible section: a hairline, then an eyebrow title and a chevron.
// Open unless `default_open` is false; the state is kept in ImGui's storage.
bool section(const char* title, bool default_open = true);

// A label column for property rows: the label, dim, then the next item
// starts at the value column and fills the rest of the line. Give the
// widget a hidden label ("##id").
void field(const char* label);
float field_label_width();

enum class Icon { copy, reload };
// A square button, a frame high, with an icon drawn in it and `tooltip`
// on hover.
bool icon_button(const char* id, Icon icon, const char* tooltip);

// Options side by side in one frame, one chosen: a segmented control as
// wide as the next item. Returns true when `index` changed.
bool segmented(const char* id, const char* const* labels, int count, int* index);

enum class Pill {
    neutral,  // .pill.off: dim text, strong border
    on,       // .pill.on: text on a faint silver fill
    light,    // .hv-live-tag: black bold text on light grey
    live,     // .st-live: white bold text on red
    warning,
    error,
};
// A rounded tag on the current line (SameLine works after it). `dot` draws
// a status dot of that color before the text (0: none).
void pill(const char* text, Pill kind, ImU32 dot = 0);
// A pill's size, for aligning a row of them.
float pill_width(const char* text, bool dot);
float pill_height();

enum class Callout { info, good, warning, error };
// A tinted box with wrapped text. With `action`, a small button in the box;
// returns true when it is pressed.
bool callout(const char* id, Callout kind, const char* text, const char* action = nullptr);

// The app name in Anton: `bright` in near-white, then `chrome` in the
// silver gradient, as the site's headings.
void wordmark(const char* bright, const char* chrome);

// A vertical gradient over the vertices added to `list` since `vertex_start`
// (the stops of the site's --chrome), keeping each vertex's alpha.
void shade_chrome(ImDrawList* list, int vertex_start, float top, float bottom);

}  // namespace ui
