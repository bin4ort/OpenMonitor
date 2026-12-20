// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Dark, high-contrast theme tokens (SPEC.md §6: btop-like density, per-metric
// accent colors) + font loading + UI-scale helpers.
//
// Pure Dear ImGui types only — no Android, no core/ includes — so the UI
// layer stays host-buildable and portable (SPEC §4.4 principle).
#pragma once

#include "imgui.h"

struct ImPlotStyle; // full type only needed in theme.cpp

namespace om::ui {

// Base font size (unscaled) that all layout math is relative to. The rendered
// size is base * style.FontScaleMain * style.FontScaleDpi (set in OmUiInit /
// by the app shell).
constexpr float kBaseFontSize = 16.0f;

// Palette tokens. Metric accents color the per-tab graphs and the tab
// underlines; `accent` is the UI chrome accent (settings-selectable preset).
struct ThemeColors {
    ImVec4 window_bg;
    ImVec4 panel_bg;
    ImVec4 border;
    ImVec4 text;
    ImVec4 text_dim;
    ImVec4 text_bright;
    ImVec4 accent;
    ImVec4 cpu;
    ImVec4 mem;
    ImVec4 net;
    ImVec4 proc;
    ImVec4 batt; // battery tab accent (issue #16)
    ImVec4 ok;   // load thresholds (0..100 percent)
    ImVec4 warn;
    ImVec4 crit;
    ImVec4 plot_grid;
};

// Default dark palette (SPEC §6).
const ThemeColors& DarkTheme();

// Paint an ImGui style and an ImPlot style from the tokens. Call on init and
// whenever the accent changes (cheap; idempotent).
void ApplyTheme(ImGuiStyle& style, const ThemeColors& colors);
void ApplyImPlotTheme(ImPlotStyle& style, const ThemeColors& colors);

// UI font: system Roboto Mono / Roboto at runtime (world-readable on AOSP),
// falling back to ImGui's embedded scalable font (permissive, ships inside
// the vendored tree). SPEC §4.2. Returns the added font (never null in
// practice — the embedded fallback always succeeds).
ImFont* LoadUiFont(ImFontAtlas& atlas, float size_px);

// Android: map display density (DPI) to a UI scale factor (~dp / 160),
// clamped to a sane band for phones and tablets.
float ComputeUiScale(int density_dpi);

// Window clear color (theme background).
ImVec4 ClearColor(const ThemeColors& colors);

// Threshold-based accent for a 0..100 percent load (btop-like green/amber/red).
ImVec4 AccentForLoad(float percent, const ThemeColors& colors);

} // namespace om::ui