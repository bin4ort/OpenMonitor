// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Responsive per-core sparkline grid (CPU tab, user layout spec 2026-12-20):
// a grid of small per-core history graphs replacing the old per-core bar
// rows. The grid adapts to core count AND orientation: PlanCoreGrid() picks
// the column count that yields the largest readable cells (~16:9 target
// aspect) that fit the available area, so 4 cores lay out 2x2 on a portrait
// phone and wider/shorter on landscape, 24 cores stay in readable tiles, and
// a single core renders one cell. Each cell carries minimal chrome: a tiny
// core label + current percent (SPEC §7: "-" when unavailable) and a
// sanitized sparkline (see graph_sanitize.h — sentinel/out-of-range samples
// never render as garbage).
#pragma once

#include "imgui.h"

#include <span>

#include "ui/theme.h"

namespace om::ui::widgets {

struct CoreGridConfig {
    int core_count = 0;                        // cells to lay out; <=0 -> empty state
    std::span<const std::span<const float>>
        core_histories; ///< [core_count] per-core history views (oldest->newest)
    std::span<const float> current_percent;    ///< per-core current % (may be shorter; <0 = unavailable)
    const ThemeColors* colors = nullptr;       ///< palette tokens (required)
    float cell_aspect = 16.0f / 9.0f;          ///< target cell width/height for planning
};

struct CoreGridPlan {
    int cols = 0;
    int rows = 0;
};

// Pure layout planning: the smallest column count whose cells all fit in
// (avail_w, avail_h) at the target aspect — i.e. the largest readable cells.
// Falls back to a single compressed row when the area is too short for even
// one full-aspect row. Returns {0, 0} for degenerate inputs.
CoreGridPlan PlanCoreGrid(int cores, float avail_w, float avail_h, float aspect);

// Lays out and draws the grid, filling the current region. core_count <= 0 or
// a null palette degrades to a dim centered placeholder (SPEC §7: no crash,
// no fabricated cells). Cells are equal-sized children; the last row may be
// partially filled when cores do not divide evenly.
void DrawCoreGrid(const char* id, const CoreGridConfig& cfg);

} // namespace om::ui::widgets