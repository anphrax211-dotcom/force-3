#pragma once

// The app's look: the ImGui style and the colors App draws with. Shared by
// the Windows app and tools/ui_shot.cpp, so a rendered PNG shows the same
// style as the app.

#include <imgui.h>

struct Palette {
    // Text.
    ImVec4 error;
    ImVec4 warning;
    ImVec4 good;
    ImVec4 dim;
    // The preview's overlay.
    ImU32 detection;
    ImU32 detection_label_text;
    ImU32 target;
    ImU32 reference;
    // Behind the ImGui window, in the swap chain's clear.
    ImVec4 clear;
};

const Palette& palette();

// Replaces the current style with the app's, scaled for `scale` (1 at 96
// DPI). Built from scratch each time: ScaleAllSizes() multiplies the current
// sizes, so a DPI change must not scale an already scaled style.
void apply_theme(float scale);
