// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Sortable table stub for the future process tab (SPEC §6: PID / NAME / STATE
// / CPU% / RSS / THREADS / UID, sortable by CPU% or RSS, top-N with scroll).
// The caller supplies rows every frame; the widget owns sorting (in place,
// stable) and reports the active sort. Numeric sort keys per column when
// available; otherwise cells sort lexicographically.
#pragma once

#include "imgui.h"

#include <span>
#include <string_view>

namespace om::ui::widgets {

struct ListColumn {
    const char* label = "";
    ImGuiTableColumnFlags column_flags = 0; // e.g. NoSort, PreferSortDescending
    float init_width_or_weight = 0.0f;      // weight under SizingStretchProp
};

struct ListRow {
    std::span<const std::string_view> cells; // one display string per column
    std::span<const float> sort_keys;        // optional numeric keys per column
};

struct ListSortState {
    int column = 0;
    bool descending = false;
};

// Begin/sort/render a sortable table. Returns false when it could not be
// begun (e.g. no columns). Rows are sorted in place when the active sort
// changes; sort_out (optional) receives the active sort.
bool DrawSortableList(const char* id, std::span<const ListColumn> columns,
                      std::span<ListRow> rows, ListSortState* sort_out,
                      const ImVec2& size = ImVec2(0.0f, 0.0f), ImGuiTableFlags extra_flags = 0);

} // namespace om::ui::widgets