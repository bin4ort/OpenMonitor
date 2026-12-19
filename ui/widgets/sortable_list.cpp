// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/widgets/sortable_list.h"

#include <algorithm>

namespace om::ui::widgets {

namespace {

bool RowLess(const ListRow& a, const ListRow& b, int column, bool descending) {
    // Numeric keys win when the column provides them; otherwise compare the
    // display cells lexicographically.
    const bool a_numeric = column < static_cast<int>(a.sort_keys.size());
    const bool b_numeric = column < static_cast<int>(b.sort_keys.size());
    int cmp = 0;
    if (a_numeric && b_numeric) {
        const float av = a.sort_keys[static_cast<size_t>(column)];
        const float bv = b.sort_keys[static_cast<size_t>(column)];
        cmp = (av < bv) ? -1 : (av > bv) ? 1 : 0;
    } else if (column < static_cast<int>(a.cells.size()) &&
               column < static_cast<int>(b.cells.size())) {
        const std::string_view as = a.cells[static_cast<size_t>(column)];
        const std::string_view bs = b.cells[static_cast<size_t>(column)];
        cmp = (as < bs) ? -1 : (as > bs) ? 1 : 0;
    }
    return descending ? (cmp > 0) : (cmp < 0);
}

} // namespace

bool DrawSortableList(const char* id, std::span<const ListColumn> columns,
                      std::span<ListRow> rows, ListSortState* sort_out,
                      const ImVec2& size, ImGuiTableFlags extra_flags) {
    if (columns.empty()) return false;

    ImGuiTableFlags flags =
        ImGuiTableFlags_Sortable | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp |
        extra_flags;
    if (size.y > 0.0f) flags |= ImGuiTableFlags_ScrollY;
    if (!ImGui::BeginTable(id, static_cast<int>(columns.size()), flags, size)) return false;

    for (const ListColumn& col : columns)
        ImGui::TableSetupColumn(col.label, col.column_flags, col.init_width_or_weight);
    ImGui::TableHeadersRow();

    if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs()) {
        if (specs->SpecsDirty && specs->SpecsCount > 0) {
            const ImGuiTableColumnSortSpecs& spec = specs->Specs[0];
            const int column = spec.ColumnIndex;
            const bool descending = (spec.SortDirection == ImGuiSortDirection_Descending);
            std::stable_sort(rows.begin(), rows.end(),
                             [column, descending](const ListRow& a, const ListRow& b) {
                                 return RowLess(a, b, column, descending);
                             });
            if (sort_out != nullptr) {
                sort_out->column = column;
                sort_out->descending = descending;
            }
            specs->SpecsDirty = false;
        }
    }

    for (ListRow& row : rows) {
        ImGui::TableNextRow();
        const int cell_count =
            static_cast<int>(std::min(row.cells.size(), columns.size()));
        for (int i = 0; i < cell_count; ++i) {
            if (ImGui::TableSetColumnIndex(i)) {
                const std::string_view cell = row.cells[static_cast<size_t>(i)];
                // SPEC §7 convention: empty/unavailable cells render as "-".
                // An empty string_view may carry a null data() pointer, and
                // ImGui's text API must never receive null (SIGSEGV otherwise).
                if (cell.empty()) {
                    ImGui::TextUnformatted("-");
                } else {
                    ImGui::TextUnformatted(cell.data(), cell.data() + cell.size());
                }
            }
        }
    }
    ImGui::EndTable();
    return true;
}

} // namespace om::ui::widgets