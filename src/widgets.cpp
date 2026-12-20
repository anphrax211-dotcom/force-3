#include "widgets.hpp"

#include "theme.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace ui {
namespace {
constexpr float kPi = 3.14159265358979f;

float scale() { return ImGui::GetStyle().FontScaleDpi; }

ImU32 with_style_alpha(ImU32 color) { return ImGui::GetColorU32(color); }

constexpr ImU32 rgb(unsigned hex, unsigned alpha = 255) {
    return IM_COL32((hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF, alpha);
}

// The visible part of an ImGui label: up to "##".
const char* label_end(const char* label) {
    const char* hidden = std::strstr(label, "##");
    return hidden ? hidden : label + std::strlen(label);
}

// A soft halo around a rounded rectangle: stacked, growing, fading fills.
void glow(ImDrawList* list, ImVec2 min, ImVec2 max, float rounding, ImU32 color, float radius) {
    constexpr int kLayers = 8;
    const float base_alpha = ((color >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
    for (int i = kLayers; i >= 1; --i) {
        const float grow = radius * static_cast<float>(i) / kLayers;
        const float fade = 1.0f - static_cast<float>(i) / (kLayers + 1);
        const ImU32 layer = (color & ~IM_COL32_A_MASK) |
                            (static_cast<ImU32>(base_alpha * fade * fade * 255.0f / kLayers * 2.0f)
                             << IM_COL32_A_SHIFT);
        list->AddRectFilled(ImVec2(min.x - grow, min.y - grow), ImVec2(max.x + grow, max.y + grow),
                            with_style_alpha(layer), rounding + grow);
    }
}

// Text with extra space after each character, as CSS letter-spacing.
// Returns its width; draws only when `list` is given.
float spaced_text(ImDrawList* list, ImVec2 pos, ImU32 color, const std::string& text,
                  float spacing) {
    float x = 0.0f;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char* begin = text.c_str() + i;
        const float advance = ImGui::CalcTextSize(begin, begin + 1).x;
        if (list) {
            list->AddText(ImVec2(pos.x + x, pos.y), color, begin, begin + 1);
        }
        x += advance + (i + 1 < text.size() ? spacing : 0.0f);
    }
    return x;
}

std::string upper(const char* text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return out;
}

ImVec2 button_size(ImVec2 size, ImVec2 text) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float available = ImGui::GetContentRegionAvail().x;
    ImVec2 out = size;
    if (out.x == 0.0f) {
        out.x = text.x + style.FramePadding.x * 2.0f;
    } else if (out.x < 0.0f) {
        out.x = std::max(4.0f, available + out.x);
    }
    if (out.y <= 0.0f) {
        out.y = ImGui::GetFrameHeight();
    }
    return out;
}

struct PillColors {
    ImU32 fill;
    ImU32 border;
    ImU32 text;
};

PillColors pill_colors(Pill kind) {
    switch (kind) {
        case Pill::on:
            return {rgb(0xc5c5c5, 28), rgb(0xc5c5c5, 51), rgb(0xf3f3f3)};
        case Pill::light:
            return {rgb(0xe9e9e9), 0, rgb(0x000000)};
        case Pill::live:
            return {rgb(0xc4302b), 0, rgb(0xffffff)};
        case Pill::warning:
            return {rgb(0xf0c95b, 22), rgb(0xf0c95b, 80), rgb(0xf0c95b)};
        case Pill::error:
            return {rgb(0x2a0f0f), rgb(0x5c2323), rgb(0xffb4b4)};
        case Pill::neutral:
        default:
            return {rgb(0xffffff, 6), rgb(0x232323), rgb(0x858585)};
    }
}

}  // namespace

void shade_chrome(ImDrawList* list, int vertex_start, float top, float bottom) {
    // --chrome: #fff 0%, #e7e7e7 42%, #c5c5c5 70%, #949494 100%.
    static const float stops[] = {0.0f, 0.42f, 0.70f, 1.0f};
    static const float values[] = {255.0f, 231.0f, 197.0f, 148.0f};
    const float height = std::max(1.0f, bottom - top);
    for (int i = vertex_start; i < list->VtxBuffer.Size; ++i) {
        ImDrawVert& vertex = list->VtxBuffer[i];
        const float t = std::clamp((vertex.pos.y - top) / height, 0.0f, 1.0f);
        int k = 0;
        while (k < 2 && t > stops[k + 1]) {
            ++k;
        }
        const float local = (t - stops[k]) / (stops[k + 1] - stops[k]);
        const auto grey = static_cast<ImU32>(values[k] + (values[k + 1] - values[k]) * local);
        vertex.col = (vertex.col & IM_COL32_A_MASK) | (grey << IM_COL32_R_SHIFT) |
                     (grey << IM_COL32_G_SHIFT) | (grey << IM_COL32_B_SHIFT);
    }
}

bool primary_button(const char* label, ImVec2 size) {
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushFont(fonts().strong, 0.0f);
    const char* end = label_end(label);
    const ImVec2 text = ImGui::CalcTextSize(label, end);
    const ImVec2 box = button_size(size, text);

    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + box.x, min.y + box.y);
    const bool pressed = ImGui::InvisibleButton(label, box);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();

    ImDrawList* list = ImGui::GetWindowDrawList();
    const float rounding = style.FrameRounding;
    if (hovered) {
        glow(list, min, max, rounding, rgb(0xc5c5c5, 90), 16.0f * scale());
    }
    const int start = list->VtxBuffer.Size;
    list->AddRectFilled(min, max, with_style_alpha(IM_COL32_WHITE), rounding);
    shade_chrome(list, start, min.y, max.y);
    if (held) {
        list->AddRectFilled(min, max, with_style_alpha(rgb(0x000000, 36)), rounding);
    }
    list->AddRect(min, max, with_style_alpha(rgb(0xffffff, 85)), rounding);
    list->AddText(ImVec2(min.x + (box.x - text.x) * 0.5f, min.y + (box.y - text.y) * 0.5f),
                  with_style_alpha(rgb(0x090909)), label, end);
    ImGui::PopFont();
    return pressed;
}

bool danger_button(const char* label, ImVec2 size) {
    ImGui::PushFont(fonts().strong, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, rgb(0x2a0f0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(0x3a1414));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgb(0x4a1919));
    ImGui::PushStyleColor(ImGuiCol_Border, rgb(0x5c2323));
    ImGui::PushStyleColor(ImGuiCol_Text, rgb(0xffb4b4));
    const ImVec2 text = ImGui::CalcTextSize(label, label_end(label));
    const bool pressed = ImGui::Button(label, button_size(size, text));
    ImGui::PopStyleColor(5);
    ImGui::PopFont();
    return pressed;
}

bool checkbox(const char* label, bool* value) {
    // A small box (the site's are 18 px), centered in a full row so its
    // label lines up with field labels and other widgets' text.
    const ImGuiStyle& style = ImGui::GetStyle();
    const float row = ImGui::GetFrameHeight();
    const float padding = 2.5f * scale();
    const float box = ImGui::GetFontSize() + padding * 2.0f;
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (row - box) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x, padding));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f * scale());
    const bool checked = *value;
    if (checked) {
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, rgb(0xffffff));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, rgb(0xc5c5c5));
    }
    const bool changed = ImGui::Checkbox(label, value);
    if (checked) {
        ImGui::PopStyleColor(2);
    }
    ImGui::PopStyleVar(2);
    return changed;
}

namespace {

// Range-slider look: the track filled up to the value, a slim handle. The
// fill is drawn first with the frame made see-through, so the value text
// stays on top. `text` is the value as the slider shows it, centered.
template <typename Slide>
bool track(float fraction, const char* text, Slide&& slide) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + ImGui::CalcItemWidth(), min.y + ImGui::GetFrameHeight());
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_FrameBg), style.FrameRounding);
    const float filled = min.x + (max.x - min.x) * std::clamp(fraction, 0.0f, 1.0f);
    if (filled > min.x + 1.0f) {
        list->AddRectFilled(min, ImVec2(filled, max.y), ImGui::GetColorU32(rgb(0xc5c5c5, 34)),
                            style.FrameRounding,
                            filled >= max.x - style.FrameRounding ? ImDrawFlags_RoundCornersAll
                                                                  : ImDrawFlags_RoundCornersLeft);
    }
    // The handle: a short silver bar at the fill's edge. Where it would
    // cross the value text it is left out, and the fill's edge shows the value.
    const float inset = 6.0f * scale();
    const float x = std::clamp(filled, min.x + 2.0f * scale(), max.x - 2.0f * scale());
    const float center = (min.x + max.x) * 0.5f;
    const float text_half = ImGui::CalcTextSize(text).x * 0.5f + 10.0f * scale();
    if (x < center - text_half || x > center + text_half) {
        list->AddLine(ImVec2(x, min.y + inset), ImVec2(x, max.y - inset),
                      ImGui::GetColorU32(rgb(0xe7e7e7)), 2.0f * scale());
    }
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, rgb(0xffffff, 8));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, rgb(0xffffff, 14));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 2.0f * scale());
    const bool changed = slide();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(5);
    return changed;
}

}  // namespace

bool slider_float(const char* id, float* value, float min, float max, const char* format) {
    char text[64];
    std::snprintf(text, sizeof(text), format, static_cast<double>(*value));
    return track((*value - min) / (max - min), text, [&] {
        return ImGui::SliderFloat(id, value, min, max, format, ImGuiSliderFlags_AlwaysClamp);
    });
}

bool slider_int(const char* id, int* value, int min, int max, const char* format) {
    char text[64];
    std::snprintf(text, sizeof(text), format, *value);
    return track(static_cast<float>(*value - min) / static_cast<float>(std::max(1, max - min)),
                 text, [&] {
                     return ImGui::SliderInt(id, value, min, max, format,
                                             ImGuiSliderFlags_AlwaysClamp);
                 });
}

void eyebrow(const char* text, const ImVec4& color) {
    ImGui::PushFont(fonts().strong, font_size::eyebrow);
    const std::string caps = upper(text);
    const float spacing = 0.2f * font_size::eyebrow * scale();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = spaced_text(ImGui::GetWindowDrawList(), pos,
                                    ImGui::GetColorU32(color), caps, spacing);
    ImGui::Dummy(ImVec2(width, ImGui::GetTextLineHeight()));
    ImGui::PopFont();
}

float eyebrow_width(const char* text) {
    ImGui::PushFont(fonts().strong, font_size::eyebrow);
    const float width =
        spaced_text(nullptr, ImVec2(), 0, upper(text), 0.2f * font_size::eyebrow * scale());
    ImGui::PopFont();
    return width;
}

bool section(const char* title, bool default_open) {
    const Palette& p = palette();
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID id = ImGui::GetID(title);
    bool open = storage->GetBool(id, default_open);

    ImDrawList* list = ImGui::GetWindowDrawList();
    ImGui::Dummy(ImVec2(0.0f, 2.0f * scale()));
    const ImVec2 line = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    list->AddLine(line, ImVec2(line.x + width, line.y), ImGui::GetColorU32(p.border), 1.0f);
    ImGui::Dummy(ImVec2(0.0f, 4.0f * scale()));

    ImGui::PushFont(fonts().strong, font_size::eyebrow);
    const ImVec2 row = ImGui::GetCursorScreenPos();
    const float height = ImGui::GetTextLineHeight() + 8.0f * scale();
    if (ImGui::InvisibleButton(title, ImVec2(width, height))) {
        open = !open;
        storage->SetBool(id, open);
    }
    const bool hovered = ImGui::IsItemHovered();
    const ImU32 color = ImGui::GetColorU32(hovered ? p.text : p.dim);
    const float text_y = row.y + (height - ImGui::GetTextLineHeight()) * 0.5f;
    spaced_text(list, ImVec2(row.x, text_y), color, upper(title),
                0.2f * font_size::eyebrow * scale());

    // The chevron, right-aligned: down when open, right when closed.
    const float r = 3.5f * scale();
    const ImVec2 c(row.x + width - r * 2.0f, row.y + height * 0.5f);
    if (open) {
        list->AddTriangleFilled(ImVec2(c.x - r, c.y - r * 0.5f), ImVec2(c.x + r, c.y - r * 0.5f),
                                ImVec2(c.x, c.y + r * 0.6f), color);
    } else {
        list->AddTriangleFilled(ImVec2(c.x - r * 0.5f, c.y - r), ImVec2(c.x - r * 0.5f, c.y + r),
                                ImVec2(c.x + r * 0.6f, c.y), color);
    }
    ImGui::PopFont();
    return open;
}

float field_label_width() { return 96.0f * scale(); }

void field(const char* label) {
    const float x = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(palette().dim, "%s", label);
    ImGui::SameLine(x + field_label_width());
    ImGui::SetNextItemWidth(-FLT_MIN);
}

bool icon_button(const char* id, Icon icon, const char* tooltip) {
    const Palette& p = palette();
    const float side = ImGui::GetFrameHeight();
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::Button(id, ImVec2(side, side));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    ImGui::SetItemTooltip("%s", tooltip);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImU32 color = ImGui::GetColorU32(hovered ? p.text : p.soft);
    const float u = side / 28.0f;  // icon units: drawn for a 28 px button
    const ImVec2 c(min.x + side * 0.5f, min.y + side * 0.5f);
    const float stroke = 1.5f * u;
    switch (icon) {
        case Icon::reload: {
            // An open ring with an arrowhead at its end.
            const float r = 6.0f * u;
            const float start = -kPi * 0.35f;
            const float end = kPi * 1.35f;
            list->PathArcTo(c, r, start, end, 24);
            list->PathStroke(color, ImDrawFlags_None, stroke);
            const ImVec2 tip(c.x + r * std::cos(start), c.y + r * std::sin(start));
            const float a = 3.2f * u;
            list->AddTriangleFilled(ImVec2(tip.x - a * 0.2f, tip.y - a * 1.1f),
                                    ImVec2(tip.x + a * 1.1f, tip.y + a * 0.15f),
                                    ImVec2(tip.x - a * 0.6f, tip.y + a * 0.75f), color);
            break;
        }
        case Icon::copy: {
            // Two overlapping sheets.
            const float w = 9.0f * u;
            const float h = 11.0f * u;
            const float shift = 3.0f * u;
            const ImVec2 back(c.x - w * 0.5f - shift * 0.5f, c.y - h * 0.5f - shift * 0.5f);
            const ImVec2 front(back.x + shift, back.y + shift);
            const float rounding = 2.0f * u;
            list->AddRect(back, ImVec2(back.x + w, back.y + h), color, rounding, 0, stroke);
            // Hides the back sheet's lines: the panel's color, then the
            // button's tint over it, as behind the icon.
            const ImVec2 front_max(front.x + w, front.y + h);
            list->AddRectFilled(front, front_max, ImGui::GetColorU32(p.surface), rounding);
            list->AddRectFilled(front, front_max,
                                ImGui::GetColorU32(held      ? ImGuiCol_ButtonActive
                                                   : hovered ? ImGuiCol_ButtonHovered
                                                             : ImGuiCol_Button),
                                rounding);
            list->AddRect(front, ImVec2(front.x + w, front.y + h), color, rounding, 0, stroke);
            break;
        }
    }
    return pressed;
}

bool segmented(const char* id, const char* const* labels, int count, int* index) {
    const Palette& p = palette();
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 size(ImGui::CalcItemWidth(), ImGui::GetFrameHeight());
    const ImVec2 max(min.x + size.x, min.y + size.y);
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_FrameBg), style.FrameRounding);
    list->AddRect(min, max, ImGui::GetColorU32(ImGuiCol_Border), style.FrameRounding);

    ImGui::PushID(id);
    bool changed = false;
    const float inset = 3.0f * scale();
    const float width = size.x / static_cast<float>(std::max(1, count));
    for (int i = 0; i < count; ++i) {
        const ImVec2 cell_min(min.x + width * static_cast<float>(i), min.y);
        ImGui::SetCursorScreenPos(cell_min);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##segment", ImVec2(width, size.y)) && *index != i) {
            *index = i;
            changed = true;
        }
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool chosen = *index == i;
        const ImVec2 a(cell_min.x + inset, cell_min.y + inset);
        const ImVec2 b(cell_min.x + width - inset, cell_min.y + size.y - inset);
        const float rounding = std::max(0.0f, style.FrameRounding - inset);
        if (chosen) {
            list->AddRectFilled(a, b, ImGui::GetColorU32(rgb(0xc5c5c5, 28)), rounding);
            list->AddRect(a, b, ImGui::GetColorU32(rgb(0xc5c5c5, 51)), rounding);
        } else if (hovered) {
            list->AddRectFilled(a, b, ImGui::GetColorU32(rgb(0xffffff, 8)), rounding);
        }
        ImGui::PushFont(chosen ? fonts().strong : nullptr, 0.0f);
        const ImVec2 text = ImGui::CalcTextSize(labels[i]);
        list->AddText(ImVec2(cell_min.x + (width - text.x) * 0.5f, min.y + (size.y - text.y) * 0.5f),
                      ImGui::GetColorU32(chosen ? p.text : (hovered ? p.soft : p.dim)), labels[i]);
        ImGui::PopFont();
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos(min);
    ImGui::Dummy(size);
    return changed;
}

namespace {

constexpr float kPillFont = font_size::eyebrow + 0.5f;

struct PillMetrics {
    float pad_x;
    float pad_y;
    float dot_radius;
    float dot_space;
    ImVec2 label;
    ImVec2 size;
};

// With the pill font pushed.
PillMetrics pill_metrics(const char* text, bool dot) {
    PillMetrics m;
    m.pad_x = 10.0f * scale();
    m.pad_y = 4.0f * scale();
    m.dot_radius = 3.5f * scale();
    m.dot_space = dot ? m.dot_radius * 2.0f + 7.0f * scale() : 0.0f;
    m.label = ImGui::CalcTextSize(text);
    m.size = ImVec2(m.label.x + m.dot_space + m.pad_x * 2.0f, m.label.y + m.pad_y * 2.0f);
    return m;
}

}  // namespace

float pill_width(const char* text, bool dot) {
    ImGui::PushFont(fonts().strong, kPillFont);
    const float width = pill_metrics(text, dot).size.x;
    ImGui::PopFont();
    return width;
}

float pill_height() {
    ImGui::PushFont(fonts().strong, kPillFont);
    const float height = pill_metrics("", false).size.y;
    ImGui::PopFont();
    return height;
}

void pill(const char* text, Pill kind, ImU32 dot) {
    ImGui::PushFont(fonts().strong, kPillFont);
    const PillColors colors = pill_colors(kind);
    const PillMetrics m = pill_metrics(text, dot != 0);
    const float pad_x = m.pad_x;
    const float pad_y = m.pad_y;
    const float dot_radius = m.dot_radius;
    const float dot_space = m.dot_space;
    const ImVec2 size = m.size;

    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + size.x, min.y + size.y);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const float rounding = size.y * 0.5f;
    if (colors.fill) {
        list->AddRectFilled(min, max, with_style_alpha(colors.fill), rounding);
    }
    if (colors.border) {
        list->AddRect(min, max, with_style_alpha(colors.border), rounding);
    }
    float x = min.x + pad_x;
    if (dot) {
        const ImVec2 center(x + dot_radius, min.y + size.y * 0.5f);
        list->AddCircleFilled(center, dot_radius * 2.0f,
                              with_style_alpha((dot & ~IM_COL32_A_MASK) | rgb(0, 40)));
        list->AddCircleFilled(center, dot_radius, with_style_alpha(dot));
        x += dot_space;
    }
    list->AddText(ImVec2(x, min.y + pad_y), with_style_alpha(colors.text), text);
    ImGui::Dummy(size);
    ImGui::PopFont();
}

bool callout(const char* id, Callout kind, const char* text, const char* action) {
    const Palette& p = palette();
    ImU32 fill = rgb(0xffffff, 8);
    ImU32 border = p.border_strong;
    ImVec4 color = p.soft;
    switch (kind) {
        case Callout::good:
            fill = rgb(0x0b140d);
            border = rgb(0x2f5e3a);
            color = p.good;
            break;
        case Callout::warning:
            fill = rgb(0xf0c95b, 16);
            border = rgb(0xf0c95b, 64);
            color = p.warning;
            break;
        case Callout::error:
            fill = rgb(0x2a0f0f);
            border = rgb(0x5c2323);
            color = ImVec4(1.0f, 0.706f, 0.706f, 1.0f);  // #ffb4b4
            break;
        case Callout::info:
            break;
    }

    ImGui::PushID(id);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float pad = 12.0f * scale();
    const float width = ImGui::GetContentRegionAvail().x;
    float action_width = 0.0f;
    if (action) {
        action_width = ImGui::CalcTextSize(action).x + style.FramePadding.x * 2.0f +
                       style.ItemSpacing.x;
    }
    const float wrap = std::max(10.0f, width - pad * 2.0f - action_width);
    const ImVec2 text_size = ImGui::CalcTextSize(text, nullptr, false, wrap);
    const float height = std::max(text_size.y, action ? ImGui::GetFrameHeight() : 0.0f) +
                         pad * 2.0f * 0.75f;

    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + width, min.y + height);
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(min, max, with_style_alpha(fill), style.FrameRounding);
    list->AddRect(min, max, with_style_alpha(border), style.FrameRounding);
    list->AddText(nullptr, 0.0f, ImVec2(min.x + pad, min.y + (height - text_size.y) * 0.5f),
                  ImGui::GetColorU32(color), text, nullptr, wrap);

    bool pressed = false;
    if (action) {
        const float button_width = action_width - style.ItemSpacing.x;
        ImGui::SetCursorScreenPos(ImVec2(max.x - pad * 0.5f - button_width,
                                         min.y + (height - ImGui::GetFrameHeight()) * 0.5f));
        pressed = ImGui::Button(action, ImVec2(button_width, 0.0f));
        ImGui::SetCursorScreenPos(min);
    }
    ImGui::Dummy(ImVec2(width, height));
    ImGui::PopID();
    return pressed;
}

void wordmark(const char* bright, const char* chrome) {
    ImGui::PushFont(fonts().display, font_size::wordmark);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImVec2 first = ImGui::CalcTextSize(bright);
    const ImVec2 second = ImGui::CalcTextSize(chrome);
    list->AddText(pos, ImGui::GetColorU32(palette().text), bright);
    const int start = list->VtxBuffer.Size;
    list->AddText(ImVec2(pos.x + first.x, pos.y), ImGui::GetColorU32(IM_COL32_WHITE), chrome);
    // The glyphs' own height, not the line's: Anton's capitals fill most of
    // it, so the gradient spans the letters.
    const float line = ImGui::GetTextLineHeight();
    shade_chrome(list, start, pos.y + line * 0.12f, pos.y + line * 0.9f);
    ImGui::Dummy(ImVec2(first.x + second.x, std::max(first.y, second.y)));
    ImGui::PopFont();
}

}  // namespace ui
