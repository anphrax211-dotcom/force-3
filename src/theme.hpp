#pragma once

// The app's look: the ImGui style, the fonts and the colors App draws with,
// after a reference website ("the site" in comments): black surfaces, hairline borders,
// silver "chrome" accents, Inter for text and Anton for the wordmark. Shared
// by the Windows app and tools/ui_shot.cpp, so a rendered PNG shows the same
// style as the app.

#include <imgui.h>

#if IMGUI_VERSION_NUM < 19200
#error "force-app needs Dear ImGui 1.92 or later (per-size fonts, style.FontScaleDpi)"
#endif

#include <filesystem>
#include <string>

struct Palette {
    // Surfaces, darkest first.
    ImU32 background;     // the window, behind the cards
    ImU32 surface;        // cards
    ImU32 raised;         // fields and inner boxes
    ImU32 border;         // card outlines, dividers
    ImU32 border_strong;  // field and button outlines
    // Text.
    ImVec4 text;
    ImVec4 soft;
    ImVec4 dim;    // secondary text and labels
    ImVec4 faint;  // hints
    ImVec4 error;
    ImVec4 warning;
    ImVec4 good;
    // Accents.
    ImU32 live;  // the red dot and the target
    // The preview's overlay.
    ImU32 detection;
    ImU32 detection_shadow;  // drawn under the boxes, for light scenes
    ImU32 detection_label_bg;
    ImU32 detection_label_text;
    ImU32 target;
    ImU32 reference;
    // Behind the ImGui window, in the swap chain's clear.
    ImVec4 clear;
};

const Palette& palette();

// Sizes in pixels at scale 1 (96 DPI); style.FontScaleDpi scales them.
namespace font_size {
constexpr float body = 14.0f;
constexpr float caption = 12.5f;  // not "small": the Windows SDK defines small as char
constexpr float eyebrow = 11.0f;
constexpr float wordmark = 30.0f;
}  // namespace font_size

struct Fonts {
    ImFont* body = nullptr;     // Inter Regular
    ImFont* strong = nullptr;   // Inter SemiBold: buttons, labels, headings
    ImFont* display = nullptr;  // Anton: the wordmark
};

// The font files to try for each role, in order, as UTF-8 paths. Empty
// entries are skipped.
struct FontFiles {
    std::string body[2];
    std::string strong[2];
    std::string display[2];
};

// FontFiles for the fonts shipped in `directory` (assets/fonts in the
// source tree, fonts\ next to force_app.exe): Inter and Anton.
FontFiles bundled_fonts(const std::filesystem::path& directory);

// Adds the fonts to ImGui's atlas, once, after ImGui::CreateContext(). A
// role whose files are all missing falls back to the next role's font
// (display to strong, strong to body) and body to ImGui's built-in font.
// Returns a line for the log: which files were used.
std::string load_fonts(const FontFiles& files);
const Fonts& fonts();

// Replaces the current style with the app's, scaled for `scale` (1 at 96
// DPI). Built from scratch each time: ScaleAllSizes() multiplies the current
// sizes, so a DPI change must not scale an already scaled style.
void apply_theme(float scale);
