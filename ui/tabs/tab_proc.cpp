// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_proc.h"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <signal.h>
#include <span>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

#include "ui/data_source.h"

namespace om::ui {

// ---------------------------------------------------------------------------
// Issue #18 kill seam. Public (not in the anonymous namespace) so the tests
// drive it directly; the ACT column is the only in-app caller.
// ---------------------------------------------------------------------------

bool CanKillProcess(int pid) {
    // The own pid is never killable: signalling it would terminate the
    // monitor itself (the app must not kill what it is looking at), so the
    // ACT cell renders the house dash for it instead of an inert button.
    // pid <= 0 is refused too: kill(0) signals the caller's whole process
    // group and kill(-1) signals every accessible process — neither is a
    // per-row action.
    return pid > 0 && pid != ::getpid();
}

bool KillProcess(int pid) {
    if (!CanKillProcess(pid)) {
        return false;
    }
    // SIGTERM: the default, catchable termination signal — the same scope a
    // same-UID user would use from a shell. Fire-and-forget by design (v1,
    // flagged as future work): no confirmation dialog, no SIGKILL
    // escalation. An uncaught SIGTERM ends the process; the row disappears
    // on the next scan because the scanner re-enumerates /proc.
    return ::kill(pid, SIGTERM) == 0;
}

namespace {

constexpr std::string_view kDash = "-";

// MiB -> "1.23 GiB" / "512 MiB" (house style, matches the MEM tab).
// Negative (or NaN) = unavailable -> "-" (SPEC §7).
std::string FormatMib(float mib) {
    if (!(mib >= 0.0f)) return std::string(kDash);
    char buf[32];
    if (mib >= 1024.0f) {
        std::snprintf(buf, sizeof(buf), "%.2f GiB", mib / 1024.0f);
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f MiB", mib);
    }
    return std::string(buf);
}

// Per-process CPU percent: negative = unavailable -> "-" (SPEC §7).
std::string FormatCpu(float pct) {
    if (!(pct >= 0.0f)) return std::string(kDash);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%.1f", pct);
    return std::string(buf);
}

// Active sort for the process list (default: CPU% descending, SPEC §6).
// Shared by DrawProcTab (meta line), DrawProcessList (pre-sort) and
// DrawProcessTable (header-click sort).
struct ListSortState {
    int column = 0;
    bool descending = false;
};

ListSortState& ProcSortState() {
    static ListSortState state{.column = 3, .descending = true};
    return state;
}

// One formatted row of the process table: 7 display cells + 7 numeric sort
// keys (house pattern: spans into per-frame stores) plus the pid the ACT
// column acts on (issue #18).
struct ProcRow {
    std::span<const std::string_view> cells;
    std::span<const float> sort_keys;
    int pid = 0;
};

// Same comparison semantics as the shared sortable-list widget's RowLess:
// numeric keys win when the column provides them, otherwise the display
// cells compare lexicographically. The widget itself is shared with the MEM
// tab and carries no action concept, so the PROC tab renders its table
// locally (see DrawProcessTable); the comparator is replicated here rather
// than extending the shared widget (separate workstream).
bool RowLess(const ProcRow& a, const ProcRow& b, int column, bool descending) {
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

// ACT column cell (issue #18). Killable rows get a plain "kill" button in
// dim text — the themed button chrome stays the subtle panel colour (no
// icon, no accent, SPEC §6 house style). The app's own pid renders the
// house dash instead of an inert button (CanKillProcess documents why).
// PushID(pid): ImGui tables do NOT push a row id onto the ID stack, so
// identical "kill" labels across rows would collide; pids are unique per
// row.
void DrawKillCell(int pid, const ThemeColors& colors) {
    if (!CanKillProcess(pid)) {
        ImGui::TextUnformatted(kDash.data(), kDash.data() + kDash.size());
        return;
    }
    ImGui::PushID(pid);
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    if (ImGui::Button("kill")) {
        // v1 is fire-and-forget (see KillProcess): SIGTERM, no confirm
        // dialog, no SIGKILL escalation. The row disappears on the next
        // scan; a kill() that fails (process already gone — race) is
        // reflected by the next scan too.
        KillProcess(pid);
    }
    ImGui::PopStyleColor();
    ImGui::PopID();
}

// SPEC §6 column set + issue #18 ACT column: PID / NAME / STATE / CPU% /
// RSS / THREADS / UID / ACT. Sortable by CPU% or RSS (SPEC §6); the rest
// are NoSort (ACT is an action column, never a sort key).
//
// Local table renderer replicating the shared sortable-list widget's
// behaviour (flags, header row, in-place sort on dirty specs, "-" for
// empty cells) but with the interactive ACT column. Keeping the widget
// untouched protects the MEM tab (sortable_list.{h,cpp} are shared and not
// owned by issue #18); extending it is a separate workstream.
void DrawProcessTable(std::span<ProcRow> rows, const ImVec2& size,
                      const ThemeColors& colors) {
    ImGuiTableFlags flags = ImGuiTableFlags_Sortable |
                            ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_SizingStretchProp;
    if (size.y > 0.0f) flags |= ImGuiTableFlags_ScrollY;
    if (!ImGui::BeginTable("##proc_list", 8, flags, size)) return;

    const ImGuiTableColumnFlags kNoSort = ImGuiTableColumnFlags_NoSort;
    ImGui::TableSetupColumn("PID", kNoSort, 0.8f);
    ImGui::TableSetupColumn("NAME", kNoSort, 2.2f);
    ImGui::TableSetupColumn("STATE", kNoSort, 0.6f);
    ImGui::TableSetupColumn("CPU%", ImGuiTableColumnFlags_PreferSortDescending,
                            0.9f);
    ImGui::TableSetupColumn("RSS", ImGuiTableColumnFlags_None, 1.0f);
    ImGui::TableSetupColumn("THREADS", kNoSort, 0.9f);
    ImGui::TableSetupColumn("UID", kNoSort, 0.8f);
    ImGui::TableSetupColumn("ACT", kNoSort, 0.7f);
    ImGui::TableHeadersRow();

    // Header-click sorting, same contract as the widget: sort in place when
    // the specs go dirty, remember the active sort, clear the dirty flag.
    if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs()) {
        if (specs->SpecsDirty && specs->SpecsCount > 0) {
            const ImGuiTableColumnSortSpecs& spec = specs->Specs[0];
            const int column = spec.ColumnIndex;
            const bool descending =
                (spec.SortDirection == ImGuiSortDirection_Descending);
            std::stable_sort(
                rows.begin(), rows.end(),
                [column, descending](const ProcRow& a, const ProcRow& b) {
                    return RowLess(a, b, column, descending);
                });
            ProcSortState().column = column;
            ProcSortState().descending = descending;
            specs->SpecsDirty = false;
        }
    }

    for (const ProcRow& row : rows) {
        ImGui::TableNextRow();
        for (int i = 0; i < 7; ++i) {
            if (ImGui::TableSetColumnIndex(i)) {
                const std::string_view cell =
                    row.cells[static_cast<size_t>(i)];
                // SPEC §7 convention: empty/unavailable cells render as "-".
                // An empty string_view may carry a null data() pointer, and
                // ImGui's text API must never receive null (SIGSEGV
                // otherwise).
                if (cell.empty()) {
                    ImGui::TextUnformatted(kDash.data(),
                                           kDash.data() + kDash.size());
                } else {
                    ImGui::TextUnformatted(cell.data(),
                                           cell.data() + cell.size());
                }
            }
        }
        if (ImGui::TableSetColumnIndex(7)) {
            DrawKillCell(row.pid, colors);
        }
    }
    ImGui::EndTable();
}

// Build the frame's formatted rows from the source's process samples and
// hand them to DrawProcessTable.
void DrawProcessList(std::span<const ProcessSample> procs, const ImVec2& size,
                     const ThemeColors& colors) {
    ListSortState& sort_state = ProcSortState();

    // Formatted cells need stable storage for the frame (house pattern from
    // the MEM tab): build the strings first, then the rows referencing them.
    // Reserving the exact per-row count keeps every string_view valid (no
    // reallocation mid-build). The cells arrays get their own persistent
    // store too: a span built from a temporary array would dangle the moment
    // the push_back statement ends (ASan: stack-use-after-scope).
    std::vector<std::string> strings;
    strings.reserve(procs.size() * 5 + 8);
    std::vector<std::array<float, 7>> keys_store;
    keys_store.reserve(procs.size());
    std::vector<std::array<std::string_view, 7>> cells_store;
    cells_store.reserve(procs.size());
    std::vector<ProcRow> rows;
    rows.reserve(procs.size());
    for (const ProcessSample& p : procs) {
        char pid_buf[12];
        std::snprintf(pid_buf, sizeof(pid_buf), "%d", p.pid);
        const std::string cpu = FormatCpu(p.cpu_percent);
        const std::string rss = FormatMib(p.rss_mib);
        char thr_buf[24];
        if (p.threads != 0) {
            std::snprintf(thr_buf, sizeof(thr_buf), "%" PRIu64, p.threads);
        } else {
            std::snprintf(thr_buf, sizeof(thr_buf), "%s", kDash.data());
        }
        char uid_buf[12];
        if (p.uid >= 0) {
            std::snprintf(uid_buf, sizeof(uid_buf), "%d", p.uid);
        } else {
            std::snprintf(uid_buf, sizeof(uid_buf), "%s", kDash.data());
        }

        const size_t pid_idx = strings.size();
        strings.emplace_back(pid_buf);
        const size_t cpu_idx = strings.size();
        strings.push_back(cpu);
        const size_t rss_idx = strings.size();
        strings.push_back(rss);
        const size_t thr_idx = strings.size();
        strings.push_back(thr_buf);
        const size_t uid_idx = strings.size();
        strings.push_back(uid_buf);

        // Sort keys: raw values. Unavailable cpu/rss (negative) and unknown
        // threads (0) / uid (<0) keep their raw keys, so they sink to the
        // bottom of a descending list — consistent with the in-place sort in
        // DrawProcessTable (which uses the same keys when the specs go
        // dirty).
        keys_store.push_back({static_cast<float>(p.pid), 0.0f, 0.0f,
                              p.cpu_percent, p.rss_mib,
                              static_cast<float>(p.threads),
                              static_cast<float>(p.uid)});
        cells_store.push_back(std::array<std::string_view, 7>{
            strings[pid_idx],
            p.name.empty() ? kDash : p.name,
            p.state.empty() ? kDash : p.state,
            strings[cpu_idx],
            strings[rss_idx],
            strings[thr_idx],
            strings[uid_idx]});
        rows.push_back(ProcRow{
            .cells = std::span<const std::string_view>(cells_store.back()),
            .sort_keys = std::span<const float>(keys_store.back()),
            .pid = p.pid});
    }

    // Pre-sort with the active sort state. The table only re-sorts when its
    // sort specs are dirty (first frame / header click), but the rows are
    // rebuilt from the source every frame — without this the list would snap
    // back to source order on the frame after a sort. Same comparison
    // semantics as the table's own sort (numeric keys win when present).
    const int col = sort_state.column;
    if (col >= 0 && col < 7) {
        const bool desc = sort_state.descending;
        std::stable_sort(
            rows.begin(), rows.end(),
            [col, desc](const ProcRow& a, const ProcRow& b) {
                return RowLess(a, b, col, desc);
            });
    }

    DrawProcessTable(rows, size, colors);
}

// Honest visibility-scope note (SPEC §7.4): plain dim text, no alarm.
constexpr const char* kVisibilityNote =
    "Only the processes this app may inspect are listed; Android hides "
    "other apps' processes from unprivileged apps.";

// Issue #18: honest kill-scope line under the visibility note. Kill scope
// equals visibility scope (same UID), so one plain sentence covers both
// (SPEC §7.4 honesty convention).
constexpr const char* kKillScopeNote =
    "Kill affects only processes this app owns (same UID); system "
    "processes are neither visible nor killable.";

} // namespace

void DrawProcTab(IDataSource& data, const ThemeColors& colors) {
    const std::span<const ProcessSample> procs = data.TopProcesses();

    // Headline (SPEC §6 top band): visible process count, big; dim meta line
    // reflects the active sort.
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_bright);
    ImGui::PushFont(nullptr, kBaseFontSize * 2.2f);
    ImGui::Text("%zu", procs.size());
    ImGui::PopFont();
    ImGui::PopStyleColor();

    const char* sort_label = "CPU%";
    if (ProcSortState().column == 4) sort_label = "RSS";
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::Text("processes \xc2\xb7 sorted by %s", sort_label);
    ImGui::PopStyleColor();

    // The notes wrap to at most a couple of lines each; measure them so the
    // list never covers them (CalcTextSize honors wrap_width).
    const ImVec2 rest = ImGui::GetContentRegionAvail();
    const float note_h =
        ImGui::CalcTextSize(kVisibilityNote, nullptr, false, rest.x).y;
    const float kill_note_h =
        ImGui::CalcTextSize(kKillScopeNote, nullptr, false, rest.x).y;
    const float list_h =
        rest.y - note_h - kill_note_h - 2.0f * ImGui::GetStyle().ItemSpacing.y;

    ImGui::BeginChild("##proc_list", ImVec2(rest.x, list_h > 0.0f ? list_h : 0.0f));
    if (procs.empty()) {
        // Graceful empty state: on a real device an unprivileged app may see
        // very few processes (SPEC §7.4) — this is normal, not an error.
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::TextUnformatted("no visible processes");
        ImGui::PopStyleColor();
    } else {
        DrawProcessList(procs, ImGui::GetContentRegionAvail(), colors);
    }
    ImGui::EndChild();

    // Footer: honest visibility scope + kill scope (SPEC §7.4, issue #18),
    // plain dim text.
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextWrapped("%s", kVisibilityNote);
    ImGui::TextWrapped("%s", kKillScopeNote);
    ImGui::PopStyleColor();
}

} // namespace om::ui
