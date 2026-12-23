// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Per-core sparkline grid (CPU tab, user layout spec 2026-12-23 supersedes
// the 2026-12-20 adaptive variant): a grid of SMALL per-core history graphs,
// two columns by default with as many rows as needed — 8 cores fit a phone
// grid without scrolling, beyond that the list scrolls (the hosting child
// window provides the scrollbar). Each cell carries: the core number
// ("Core 3"), its current FREQUENCY (MHz, SPEC §6 frequency meter) and its
// current LOAD percent (SPEC §7: "-" when unavailable), plus a sanitized
// sparkline (see graph_sanitize.h — sentinel/out-of-range samples never
// render as garbage).
//
// Column expansion headroom: `CoreGridConfig::columns` and the planner's
// `columns` argument accept an explicit column count (> 0) for tablets,
// future many-core devices, and reuse by the NPU/GPU tabs; 0 selects the
// phone default (two columns, one for a single core).
#pragma once

#include <span>
#include <string>

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui::widgets {

struct CoreGridConfig {
    int core_count = 0;                        // cells to lay out; <=0 -> empty state
    std::span<const std::span<const float>>
        core_histories; ///< [core_count] per-core history views (oldest->newest)
    std::span<const float> current_percent;    ///< per-core current % (may be shorter; <0 = unavailable)
    const ThemeColors* colors = nullptr;       ///< palette tokens (required)
    float cell_aspect = 16.0f / 9.0f;          ///< target cell width/height for planning
    // --- additive 2026-12-23 (per-core frequency + load cell readings) ---
    std::span<const float> per_core_freq_mhz;  ///< per-core current MHz, aligned to
                                               ///< core_count like current_percent; <0 = unavailable
    int columns = 0;  ///< explicit column count (>0, clamped to core_count); 0 =
                      ///< phone default (two columns; one for a single core)
};

struct CoreGridPlan {
    int cols = 0;
    int rows = 0;
};

// Pure layout planning (user spec 2026-12-23): TWO columns by default — one
// column when there is a single core — with as many rows as needed
// (rows = ceil(cores/cols)). Cells keep the target aspect and overflow
// scrolls instead of being compressed, so the planner no longer fits rows
// into avail_h. `columns` (> 0) overrides the default for wider devices
// (tablets, many-core) and is clamped to [1, cores]. Returns {0, 0} for
// degenerate inputs (non-positive core count / area / aspect).
CoreGridPlan PlanCoreGrid(int cores, float avail_w, float avail_h, float aspect,
                          int columns = 0);

// Pure cell-text formatting (no ImGui needed; unit-testable). Sentinel
// convention per SPEC §7: negative / non-finite -> "-".
//   CoreCellLabelText: "Core 3"
//   CoreCellFreqText:  "1800 MHz" / "-"
//   CoreCellLoadText:  "42%" (clamped to 0..100) / "-"
std::string CoreCellLabelText(int core);
std::string CoreCellFreqText(float mhz);
std::string CoreCellLoadText(float percent);

// Lays out and draws the grid, filling the current region. core_count <= 0 or
// a null palette degrades to a dim centered placeholder (SPEC §7: no crash,
// no fabricated cells). Cells are equal-sized children at the target aspect;
// when the rows exceed the region the content overflows and the HOSTING child
// window scrolls (the CPU tab wraps the grid in one). The last row may be
// partially filled when cores do not divide evenly.
void DrawCoreGrid(const char* id, const CoreGridConfig& cfg);

} // namespace om::ui::widgets