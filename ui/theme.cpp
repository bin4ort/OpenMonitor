// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/theme.h"

#include "implot.h"

#include <algorithm>

namespace om::ui {

namespace {

ImVec4 WithAlpha(const ImVec4& c, float a) { return ImVec4(c.x, c.y, c.z, a); }

ImVec4 Lighten(const ImVec4& c, float delta) {
    return ImVec4(std::min(1.0f, c.x + delta), std::min(1.0f, c.y + delta),
                  std::min(1.0f, c.z + delta), c.w);
}

} // namespace

const ThemeColors& DarkTheme() {
    static const ThemeColors kColors = {
        .window_bg = ImVec4(0.062f, 0.072f, 0.084f, 1.0f),
        .panel_bg = ImVec4(0.10f, 0.115f, 0.135f, 1.0f),
        .border = ImVec4(0.22f, 0.24f, 0.27f, 1.0f),
        .text = ImVec4(0.87f, 0.89f, 0.92f, 1.0f),
        .text_dim = ImVec4(0.55f, 0.58f, 0.63f, 1.0f),
        .text_bright = ImVec4(0.98f, 0.98f, 0.99f, 1.0f),
        .accent = ImVec4(0.31f, 0.80f, 0.92f, 1.0f), // cyan (default preset)
        .cpu = ImVec4(0.30f, 0.78f, 0.88f, 1.0f),
        .mem = ImVec4(0.70f, 0.60f, 0.95f, 1.0f),    // violet
        .net = ImVec4(0.95f, 0.75f, 0.35f, 1.0f),    // amber
        .proc = ImVec4(0.50f, 0.85f, 0.55f, 1.0f),   // green
        .batt = ImVec4(0.62f, 0.86f, 0.38f, 1.0f),   // yellow-green (battery)
        .ok = ImVec4(0.45f, 0.80f, 0.50f, 1.0f),
        .warn = ImVec4(0.95f, 0.78f, 0.35f, 1.0f),
        .crit = ImVec4(0.94f, 0.42f, 0.38f, 1.0f),
        .plot_grid = ImVec4(0.17f, 0.19f, 0.22f, 1.0f),
    };
    return kColors;
}

void ApplyTheme(ImGuiStyle& style, const ThemeColors& c) {
    // Dense, flat, btop-like metrics (SPEC §6). ScaleAllSizes() is applied
    // on top of these by OmUiInit for the device scale.
    style.WindowPadding = ImVec2(10, 8);
    style.FramePadding = ImVec2(10, 7); // larger touch targets (was 8,4 — too small for fingers)
    style.ItemSpacing = ImVec2(8, 6);
    style.ItemInnerSpacing = ImVec2(6, 4);
    style.IndentSpacing = 16;
    style.CellPadding = ImVec2(6, 4);
    style.ScrollbarSize = 10;
    style.GrabMinSize = 10;
    style.WindowRounding = 0;
    style.ChildRounding = 0;
    style.PopupRounding = 4;
    style.FrameRounding = 3;
    style.GrabRounding = 4;
    style.ScrollbarRounding = 5;
    style.WindowBorderSize = 0;
    style.ChildBorderSize = 0;
    style.FrameBorderSize = 0;
    style.PopupBorderSize = 1;

    style.Colors[ImGuiCol_Text] = c.text;
    style.Colors[ImGuiCol_TextDisabled] = c.text_dim;
    style.Colors[ImGuiCol_TextLink] = c.accent;
    style.Colors[ImGuiCol_TextSelectedBg] = WithAlpha(c.accent, 0.35f);
    style.Colors[ImGuiCol_WindowBg] = c.window_bg;
    style.Colors[ImGuiCol_ChildBg] = Lighten(c.window_bg, 0.02f);
    style.Colors[ImGuiCol_PopupBg] = c.panel_bg;
    style.Colors[ImGuiCol_Border] = c.border;
    style.Colors[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_FrameBg] = c.panel_bg;
    style.Colors[ImGuiCol_FrameBgHovered] = Lighten(c.panel_bg, 0.05f);
    style.Colors[ImGuiCol_FrameBgActive] = Lighten(c.panel_bg, 0.09f);
    style.Colors[ImGuiCol_TitleBg] = c.panel_bg;
    style.Colors[ImGuiCol_TitleBgActive] = c.panel_bg;
    style.Colors[ImGuiCol_TitleBgCollapsed] = c.panel_bg;
    style.Colors[ImGuiCol_MenuBarBg] = c.panel_bg;
    style.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_ScrollbarGrab] = Lighten(c.border, 0.08f);
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = Lighten(c.border, 0.16f);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = c.accent;
    style.Colors[ImGuiCol_CheckMark] = c.accent;
    style.Colors[ImGuiCol_CheckboxSelectedBg] = WithAlpha(c.accent, 0.25f);
    style.Colors[ImGuiCol_SliderGrab] = c.accent;
    style.Colors[ImGuiCol_SliderGrabActive] = Lighten(c.accent, 0.12f);
    style.Colors[ImGuiCol_Button] = c.panel_bg;
    style.Colors[ImGuiCol_ButtonHovered] = Lighten(c.panel_bg, 0.07f);
    style.Colors[ImGuiCol_ButtonActive] = WithAlpha(c.accent, 0.55f);
    style.Colors[ImGuiCol_Header] = Lighten(c.panel_bg, 0.03f);
    style.Colors[ImGuiCol_HeaderHovered] = Lighten(c.panel_bg, 0.09f);
    style.Colors[ImGuiCol_HeaderActive] = WithAlpha(c.accent, 0.5f);
    style.Colors[ImGuiCol_Separator] = c.border;
    style.Colors[ImGuiCol_SeparatorHovered] = c.accent;
    style.Colors[ImGuiCol_SeparatorActive] = c.accent;
    style.Colors[ImGuiCol_ResizeGrip] = WithAlpha(c.border, 0.4f);
    style.Colors[ImGuiCol_ResizeGripHovered] = WithAlpha(c.accent, 0.6f);
    style.Colors[ImGuiCol_ResizeGripActive] = c.accent;
    style.Colors[ImGuiCol_Tab] = c.panel_bg;
    style.Colors[ImGuiCol_TabHovered] = Lighten(c.panel_bg, 0.09f);
    style.Colors[ImGuiCol_TabSelected] = WithAlpha(c.accent, 0.30f);
    style.Colors[ImGuiCol_TabSelectedOverline] = c.accent;
    style.Colors[ImGuiCol_TabDimmed] = Lighten(c.window_bg, 0.03f);
    style.Colors[ImGuiCol_TabDimmedSelected] = WithAlpha(c.accent, 0.18f);
    style.Colors[ImGuiCol_TabDimmedSelectedOverline] = WithAlpha(c.accent, 0.6f);
    style.Colors[ImGuiCol_PlotLines] = c.cpu;
    style.Colors[ImGuiCol_PlotLinesHovered] = c.accent;
    style.Colors[ImGuiCol_PlotHistogram] = c.mem;
    style.Colors[ImGuiCol_PlotHistogramHovered] = WithAlpha(c.accent, 0.8f);
    style.Colors[ImGuiCol_TableHeaderBg] = Lighten(c.panel_bg, 0.05f);
    style.Colors[ImGuiCol_TableBorderStrong] = c.border;
    style.Colors[ImGuiCol_TableBorderLight] = Lighten(c.window_bg, 0.06f);
    style.Colors[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.03f);
    style.Colors[ImGuiCol_InputTextCursor] = c.text_bright;
    style.Colors[ImGuiCol_NavCursor] = c.accent;
    style.Colors[ImGuiCol_NavWindowingHighlight] = WithAlpha(c.accent, 0.7f);
    style.Colors[ImGuiCol_NavWindowingDimBg] = ImVec4(0, 0, 0, 0.5f);
    style.Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
    style.Colors[ImGuiCol_TreeLines] = c.border;
    style.Colors[ImGuiCol_DragDropTarget] = c.accent;
    style.Colors[ImGuiCol_DragDropTargetBg] = WithAlpha(c.panel_bg, 0.9f);
    style.Colors[ImGuiCol_UnsavedMarker] = c.warn;
}

void ApplyImPlotTheme(ImPlotStyle& style, const ThemeColors& c) {
    // Transparent plot/frame backgrounds let the parent panel show through.
    style.Colors[ImPlotCol_PlotBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImPlotCol_PlotBorder] = c.border;
    style.Colors[ImPlotCol_FrameBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImPlotCol_AxisBg] = ImVec4(0, 0, 0, 0);
    style.Colors[ImPlotCol_AxisBgHovered] = ImVec4(0, 0, 0, 0);
    style.Colors[ImPlotCol_AxisBgActive] = ImVec4(0, 0, 0, 0);
    style.Colors[ImPlotCol_AxisGrid] = c.plot_grid;
    style.Colors[ImPlotCol_AxisTick] = c.border;
    style.Colors[ImPlotCol_AxisText] = c.text_dim;
    style.Colors[ImPlotCol_TitleText] = c.text;
    style.Colors[ImPlotCol_InlayText] = c.text_dim;
    style.Colors[ImPlotCol_LegendBg] = WithAlpha(c.panel_bg, 0.9f);
    style.Colors[ImPlotCol_LegendBorder] = c.border;
    style.Colors[ImPlotCol_LegendText] = c.text;
    style.Colors[ImPlotCol_Crosshairs] = WithAlpha(c.accent, 0.7f);
    style.Colors[ImPlotCol_Selection] = WithAlpha(c.accent, 0.3f);
    style.MinorAlpha = 0.12f;
}

ImFont* LoadUiFont(ImFontAtlas& atlas, float size_px) {
    // SPEC §4.2: system Roboto at runtime; embedded permissive fallback.
    // Roboto Mono first — SPEC §6 wants monospace-ish numerics.
    static const char* kCandidates[] = {
        "/system/fonts/RobotoMono-Regular.ttf",
        "/system/fonts/Roboto-Regular.ttf",
        "/system/fonts/RobotoMono-Medium.ttf",
    };
    ImFontConfig cfg;
    cfg.Flags |= ImFontFlags_NoLoadError; // missing file -> null, no assert
    for (const char* path : kCandidates) {
        if (ImFont* font = atlas.AddFontFromFileTTF(path, size_px, &cfg)) return font;
    }
    ImFontConfig vec_cfg;
    vec_cfg.SizePixels = size_px;
    return atlas.AddFontDefaultVector(&vec_cfg); // embedded scalable fallback
}

float ComputeUiScale(int density_dpi) {
    if (density_dpi <= 0) density_dpi = 160;
    // Physically-correct scale is density/160. The old 2.8 cap made high-density
    // phones (480-640 dpi) render the entire UI smaller than intended; 4.0 covers
    // every real device (max Android density bucket is 640 dpi).
    return std::clamp(density_dpi / 160.0f, 1.0f, 4.0f);
}

ImVec4 ClearColor(const ThemeColors& colors) {
    return ImVec4(colors.window_bg.x, colors.window_bg.y, colors.window_bg.z, 1.0f);
}

ImVec4 AccentForLoad(float percent, const ThemeColors& colors) {
    if (percent < 60.0f) return colors.ok;
    if (percent < 85.0f) return colors.warn;
    return colors.crit;
}

} // namespace om::ui