#include "theme.hpp"

#include <filesystem>
#include <system_error>

namespace {

// #rrggbb plus alpha, for ImU32 and ImVec4 colors.
constexpr ImU32 rgb(unsigned hex, unsigned alpha = 255) {
    return IM_COL32((hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF, alpha);
}

ImVec4 vec(unsigned hex, float alpha = 1.0f) {
    return ImVec4(((hex >> 16) & 0xFF) / 255.0f, ((hex >> 8) & 0xFF) / 255.0f,
                  (hex & 0xFF) / 255.0f, alpha);
}

Fonts g_fonts;

bool exists(const std::string& path) {
    std::error_code ec;
    return !path.empty() && std::filesystem::is_regular_file(std::filesystem::u8path(path), ec);
}

// The first file that exists, added to the atlas; nothing if none does.
ImFont* add_first(const std::string (&candidates)[2], std::string& used) {
    for (const std::string& path : candidates) {
        if (exists(path)) {
            if (ImFont* font =
                    ImGui::GetIO().Fonts->AddFontFromFileTTF(path.c_str(), font_size::body)) {
                used = path;
                return font;
            }
        }
    }
    return nullptr;
}

}  // namespace

const Palette& palette() {
    // The site's CSS variables: --bg #000, --surface #060606, --raised
    // #0a0a0a, --border #161616, --border-strong #232323, --text #f3f3f3,
    // --soft #d9d9d9, --muted #858585, --faint #555, --brand #c5c5c5.
    static const Palette colors{
        rgb(0x000000),            // background
        rgb(0x060606),            // surface
        rgb(0x0a0a0a),            // raised
        rgb(0x161616),            // border
        rgb(0x232323),            // border_strong
        vec(0xf3f3f3),            // text
        vec(0xd9d9d9),            // soft
        vec(0x858585),            // dim
        vec(0x555555),            // faint
        vec(0xff9b9b),            // error
        vec(0xf0c95b),            // warning
        vec(0x7be38f),            // good
        rgb(0xe0242b),            // live
        rgb(0xe7e7e7),            // detection
        rgb(0x000000, 170),       // detection_shadow
        rgb(0x0a0a0a, 230),       // detection_label_bg
        rgb(0xf3f3f3),            // detection_label_text
        rgb(0xe0242b),            // target
        rgb(0xffffff, 150),       // reference
        vec(0x000000),            // clear
    };
    return colors;
}

FontFiles bundled_fonts(const std::filesystem::path& directory) {
    FontFiles files;
    files.body[0] = (directory / "Inter-Regular.ttf").u8string();
    files.strong[0] = (directory / "Inter-SemiBold.ttf").u8string();
    files.display[0] = (directory / "Anton-Regular.ttf").u8string();
    return files;
}

std::string load_fonts(const FontFiles& files) {
    ImGuiIO& io = ImGui::GetIO();
    std::string body_file;
    std::string strong_file;
    std::string display_file;
    g_fonts.body = add_first(files.body, body_file);
    if (!g_fonts.body) {
        g_fonts.body = io.Fonts->AddFontDefaultVector();
        body_file = "ImGui's built-in font";
    }
    g_fonts.strong = add_first(files.strong, strong_file);
    if (!g_fonts.strong) {
        g_fonts.strong = g_fonts.body;
        strong_file = "the text font";
    }
    g_fonts.display = add_first(files.display, display_file);
    if (!g_fonts.display) {
        g_fonts.display = g_fonts.strong;
        display_file = "the label font";
    }
    io.FontDefault = g_fonts.body;
    return "fonts: text " + body_file + ", labels " + strong_file + ", wordmark " + display_file;
}

const Fonts& fonts() { return g_fonts; }

void apply_theme(float scale) {
    const Palette& p = palette();
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);

    style.FontSizeBase = font_size::body;
    style.WindowPadding = ImVec2(16.0f, 16.0f);
    style.FramePadding = ImVec2(12.0f, 7.0f);
    style.CellPadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(10.0f, 9.0f);
    style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
    style.IndentSpacing = 18.0f;
    style.ScrollbarSize = 10.0f;
    style.GrabMinSize = 12.0f;

    // .btn and inputs: 10 px; cards: 16 px; pills: round.
    style.WindowRounding = 0.0f;
    style.ChildRounding = 16.0f;
    style.FrameRounding = 10.0f;
    style.PopupRounding = 12.0f;
    style.GrabRounding = 99.0f;
    style.ScrollbarRounding = 99.0f;
    style.TabRounding = 10.0f;
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.SeparatorTextBorderSize = 1.0f;
    style.SelectableTextAlign = ImVec2(0.0f, 0.5f);

    ImVec4* c = style.Colors;
    const auto col = [](ImU32 color) { return ImGui::ColorConvertU32ToFloat4(color); };
    c[ImGuiCol_Text] = p.text;
    c[ImGuiCol_TextDisabled] = p.faint;
    c[ImGuiCol_WindowBg] = col(p.background);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = col(p.raised);
    c[ImGuiCol_Border] = col(p.border_strong);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = col(p.raised);
    c[ImGuiCol_FrameBgHovered] = vec(0x111111);
    c[ImGuiCol_FrameBgActive] = vec(0x161616);
    c[ImGuiCol_CheckboxSelectedBg] = vec(0xe5e5e5);
    c[ImGuiCol_CheckMark] = vec(0x000000);
    c[ImGuiCol_SliderGrab] = vec(0xc5c5c5);
    c[ImGuiCol_SliderGrabActive] = vec(0xffffff);
    // .btn-ghost: a faint fill, a strong border, soft text.
    c[ImGuiCol_Button] = vec(0xffffff, 0.035f);
    c[ImGuiCol_ButtonHovered] = vec(0xffffff, 0.07f);
    c[ImGuiCol_ButtonActive] = vec(0xffffff, 0.11f);
    c[ImGuiCol_Header] = vec(0xffffff, 0.06f);
    c[ImGuiCol_HeaderHovered] = vec(0xffffff, 0.08f);
    c[ImGuiCol_HeaderActive] = vec(0xffffff, 0.12f);
    c[ImGuiCol_Separator] = col(p.border);
    c[ImGuiCol_SeparatorHovered] = vec(0x525252);
    c[ImGuiCol_SeparatorActive] = vec(0xc5c5c5);
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ResizeGripHovered] = vec(0x525252);
    c[ImGuiCol_ResizeGripActive] = vec(0xc5c5c5);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = vec(0x232323);
    c[ImGuiCol_ScrollbarGrabHovered] = vec(0x333333);
    c[ImGuiCol_ScrollbarGrabActive] = vec(0x525252);
    c[ImGuiCol_TableHeaderBg] = col(p.raised);
    c[ImGuiCol_TableBorderStrong] = col(p.border);
    c[ImGuiCol_TableBorderLight] = col(p.border);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = vec(0xffffff, 0.02f);
    c[ImGuiCol_TextSelectedBg] = vec(0xffffff, 0.16f);
    c[ImGuiCol_TextLink] = p.soft;
    c[ImGuiCol_InputTextCursor] = p.text;
    c[ImGuiCol_NavCursor] = vec(0xc5c5c5);
    c[ImGuiCol_DragDropTarget] = vec(0xc5c5c5);
    c[ImGuiCol_PlotLines] = vec(0xc5c5c5);
    c[ImGuiCol_PlotHistogram] = vec(0xc5c5c5);
    c[ImGuiCol_ModalWindowDimBg] = vec(0x000000, 0.6f);

    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
    ImGui::GetStyle() = style;
}
