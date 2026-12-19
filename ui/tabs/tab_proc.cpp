// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_proc.h"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "ui/data_source.h"
#include "ui/widgets/sortable_list.h"

namespace om::ui {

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
// Shared by DrawProcTab (meta line) and DrawProcessList (pre-sort + widget).
widgets::ListSortState& ProcSortState() {
    static widgets::ListSortState state{.column = 3, .descending = true};
    return state;
}

// SPEC §6 column set: PID / NAME / STATE / CPU% / RSS / THREADS / UID.
// Sortable by CPU% or RSS (SPEC §6); the remaining columns are NoSort.
void DrawProcessList(std::span<const ProcessSample> procs, const ImVec2& size) {
    widgets::ListSortState& sort_state = ProcSortState();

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
    std::vector<widgets::ListRow> rows;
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
        // bottom of a descending list — consistent with the widget's own
        // in-place sort (which uses the same keys when the specs go dirty).
        keys_store.push_back({static_cast<float>(p.pid), 0.0f, 0.0f, p.cpu_percent,
                              p.rss_mib, static_cast<float>(p.threads),
                              static_cast<float>(p.uid)});
        cells_store.push_back(std::array<std::string_view, 7>{
            strings[pid_idx],
            p.name.empty() ? kDash : p.name,
            p.state.empty() ? kDash : p.state,
            strings[cpu_idx],
            strings[rss_idx],
            strings[thr_idx],
            strings[uid_idx]});
        rows.push_back(widgets::ListRow{
            .cells = std::span<const std::string_view>(cells_store.back()),
            .sort_keys = std::span<const float>(keys_store.back())});
    }

    // Pre-sort with the active sort state. The widget only re-sorts when its
    // sort specs are dirty (first frame / header click), but the rows are
    // rebuilt from the source every frame — without this the list would snap
    // back to source order on the frame after a sort. Same comparison
    // semantics as the widget (numeric keys win when present).
    const int col = sort_state.column;
    if (col >= 0 && col < 7) {
        const bool desc = sort_state.descending;
        std::stable_sort(rows.begin(), rows.end(),
                         [col, desc](const widgets::ListRow& a, const widgets::ListRow& b) {
                             if (col >= static_cast<int>(a.sort_keys.size()) ||
                                 col >= static_cast<int>(b.sort_keys.size())) {
                                 return false;
                             }
                             const float av = a.sort_keys[static_cast<size_t>(col)];
                             const float bv = b.sort_keys[static_cast<size_t>(col)];
                             const int cmp = (av < bv) ? -1 : (av > bv) ? 1 : 0;
                             return desc ? (cmp > 0) : (cmp < 0);
                         });
    }

    static const widgets::ListColumn kColumns[] = {
        {.label = "PID", .column_flags = ImGuiTableColumnFlags_NoSort,
         .init_width_or_weight = 0.8f},
        {.label = "NAME", .column_flags = ImGuiTableColumnFlags_NoSort,
         .init_width_or_weight = 2.2f},
        {.label = "STATE", .column_flags = ImGuiTableColumnFlags_NoSort,
         .init_width_or_weight = 0.6f},
        {.label = "CPU%", .column_flags = ImGuiTableColumnFlags_PreferSortDescending,
         .init_width_or_weight = 0.9f},
        {.label = "RSS", .column_flags = ImGuiTableColumnFlags_None,
         .init_width_or_weight = 1.0f},
        {.label = "THREADS", .column_flags = ImGuiTableColumnFlags_NoSort,
         .init_width_or_weight = 0.9f},
        {.label = "UID", .column_flags = ImGuiTableColumnFlags_NoSort,
         .init_width_or_weight = 0.8f},
    };
    widgets::DrawSortableList("##proc_list", kColumns, rows, &sort_state, size);
}

// Honest visibility-scope note (SPEC §7.4): plain dim text, no alarm.
constexpr const char* kVisibilityNote =
    "Only the processes this app may inspect are listed; Android hides "
    "other apps' processes from unprivileged apps.";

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

    // The visibility note wraps to at most a couple of lines; measure it so
    // the list never covers it (CalcTextSize honors wrap_width).
    const ImVec2 rest = ImGui::GetContentRegionAvail();
    const float note_h =
        ImGui::CalcTextSize(kVisibilityNote, nullptr, false, rest.x).y;
    const float list_h =
        rest.y - note_h - ImGui::GetStyle().ItemSpacing.y;

    ImGui::BeginChild("##proc_list", ImVec2(rest.x, list_h > 0.0f ? list_h : 0.0f));
    if (procs.empty()) {
        // Graceful empty state: on a real device an unprivileged app may see
        // very few processes (SPEC §7.4) — this is normal, not an error.
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::TextUnformatted("no visible processes");
        ImGui::PopStyleColor();
    } else {
        DrawProcessList(procs, ImGui::GetContentRegionAvail());
    }
    ImGui::EndChild();

    // Footer: honest visibility scope (SPEC §7.4), plain dim text.
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextWrapped("%s", kVisibilityNote);
    ImGui::PopStyleColor();
}

} // namespace om::ui