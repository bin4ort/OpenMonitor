// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Generic history-graph widget over ImPlot (SPEC §6: "ImPlot history graph in
// the middle"). Input: one or more contiguous sample series (oldest->newest —
// slice ring buffers; see IDataSource), a unit label, per-series colors.
// Samples are plain floats (ImPlot converts internally).
#pragma once

#include "imgui.h"

#include <span>
#include <string_view>

namespace om::ui::widgets {

struct GraphSeries {
    std::string_view label;         // legend/tooltip name (only shown with show_legend)
    const float* samples = nullptr; // contiguous, oldest->newest
    int count = 0;
    ImVec4 color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    bool filled = false;            // shaded area down to y=0
    float line_weight = 1.5f;
};

struct GraphConfig {
    const char* y_unit = nullptr; // axis label, e.g. "%" or "MiB"
    float y_min = 0.0f;
    float y_max = 100.0f;
    bool auto_scale = false; // true: fit Y to data instead of the fixed range
    bool show_legend = false;
    bool interactive = true; // false: disable pan/zoom gestures (touch-first)
    float height = 0.0f;     // <=0: fill the available height
};

void DrawHistoryGraph(const char* id, std::span<const GraphSeries> series,
                      const GraphConfig& cfg);

} // namespace om::ui::widgets