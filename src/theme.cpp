#include "theme.hpp"

const Palette& palette() {
    static const Palette colors{
        ImVec4(1.0f, 0.4f, 0.4f, 1.0f),     // error
        ImVec4(1.0f, 0.75f, 0.3f, 1.0f),    // warning
        ImVec4(0.5f, 0.9f, 0.5f, 1.0f),     // good
        ImVec4(0.6f, 0.6f, 0.6f, 1.0f),     // dim
        IM_COL32(0, 210, 0, 255),           // detection
        IM_COL32(0, 0, 0, 255),             // detection_label_text
        IM_COL32(255, 60, 60, 255),         // target
        IM_COL32(255, 220, 0, 255),         // reference
        ImVec4(0.08f, 0.08f, 0.09f, 1.0f),  // clear
    };
    return colors;
}

void apply_theme(float scale) {
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    style.ScaleAllSizes(scale);
#if IMGUI_VERSION_NUM >= 19200
    style.FontScaleDpi = scale;
#else
    ImGui::GetIO().FontGlobalScale = scale;
#endif
    ImGui::GetStyle() = style;
}
