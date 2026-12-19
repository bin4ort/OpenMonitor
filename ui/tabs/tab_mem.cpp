// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_mem.h"

#include <array>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "ui/data_source.h"
#include "ui/tabs/tab_shell.h"
#include "ui/widgets/history_graph.h"
#include "ui/widgets/sortable_list.h"

namespace om::ui {

namespace {

// MiB -> "1.23 GiB" / "512 MiB" style strings.
std::string FormatSize(float mib) {
    char buf[32];
    if (mib >= 1024.0f) std::snprintf(buf, sizeof(buf), "%.2f GiB", mib / 1024.0f);
    else std::snprintf(buf, sizeof(buf), "%.0f MiB", mib);
    return std::string(buf);
}

void DetailRow(std::string_view label, std::string_view value, const ThemeColors& colors) {
    std::string padded(label);
    while (padded.size() < 10) padded += ' ';
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted(padded.c_str(), padded.c_str() + padded.size());
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (value.empty()) value = "-"; // SPEC §7: empty/unavailable -> "-" (also guards null data())
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
    ImGui::TextUnformatted(value.data(), value.data() + value.size());
    ImGui::PopStyleColor();
}

// Top-consumers list: NAME / PID / STATE / CPU% / RSS (SPEC §6 column set,
// minus THREADS/UID which arrive with the PROC tab). Sortable by PID / CPU% /
// RSS; default CPU% descending.
void DrawTopConsumers(std::span<const ProcessSample> procs) {
    static widgets::ListSortState sort_state{.column = 3, .descending = true};

    // Formatted cells need stable storage for the frame: build all strings
    // first (reserved so no reallocation invalidates the views), then rows.
    // The cell arrays themselves must outlive the loop too: binding a span
    // to a std::array TEMPORARY dangles the moment the full-expression ends
    // (that was a live SIGSEGV on the MEM tab — row.cells pointed at freed
    // stack memory by the time DrawSortableList rendered them).
    std::vector<std::string> strings;
    strings.reserve(procs.size() * 3 + 8);
    std::vector<std::array<std::string_view, 5>> cell_store;
    cell_store.reserve(procs.size());
    std::vector<std::array<float, 5>> keys_store;
    keys_store.reserve(procs.size());
    std::vector<widgets::ListRow> rows;
    rows.reserve(procs.size());
    for (const ProcessSample& p : procs) {
        char pid_buf[12];
        std::snprintf(pid_buf, sizeof(pid_buf), "%d", p.pid);
        char cpu_buf[8];
        std::snprintf(cpu_buf, sizeof(cpu_buf), "%.1f", p.cpu_percent);
        char rss_buf[10];
        std::snprintf(rss_buf, sizeof(rss_buf), "%.0f", p.rss_mib);
        const size_t pid_idx = strings.size();
        strings.emplace_back(pid_buf);
        const size_t cpu_idx = strings.size();
        strings.emplace_back(cpu_buf);
        const size_t rss_idx = strings.size();
        strings.emplace_back(rss_buf);
        cell_store.push_back(std::array<std::string_view, 5>{
            p.name, strings[pid_idx], p.state, strings[cpu_idx], strings[rss_idx]});
        keys_store.push_back({0.0f, static_cast<float>(p.pid), 0.0f, p.cpu_percent, p.rss_mib});
    }
    for (size_t i = 0; i < cell_store.size(); ++i) {
        rows.push_back(widgets::ListRow{
            .cells = std::span<const std::string_view>(cell_store[i]),
            .sort_keys = std::span<const float>(keys_store[i])});
    }

    static const widgets::ListColumn kColumns[] = {
        {.label = "NAME", .column_flags = ImGuiTableColumnFlags_NoSort, .init_width_or_weight = 2.2f},
        {.label = "PID", .column_flags = ImGuiTableColumnFlags_None, .init_width_or_weight = 0.8f},
        {.label = "STATE", .column_flags = ImGuiTableColumnFlags_NoSort, .init_width_or_weight = 0.7f},
        {.label = "CPU%", .column_flags = ImGuiTableColumnFlags_PreferSortDescending,
         .init_width_or_weight = 0.9f},
        {.label = "RSS", .column_flags = ImGuiTableColumnFlags_None, .init_width_or_weight = 1.0f},
    };
    widgets::DrawSortableList("##top_consumers", kColumns, rows, &sort_state,
                              ImGui::GetContentRegionAvail());
}

void DrawDetailsBody(const MemSample& mem, std::span<const ProcessSample> procs,
                     const ThemeColors& colors) {
    DetailRow("total", FormatSize(mem.total_mib), colors);
    const float used_pct =
        mem.total_mib > 0.0f ? mem.used_mib * 100.0f / mem.total_mib : 0.0f;
    DetailRow("used", FormatSize(mem.used_mib) + " (" + std::to_string(static_cast<int>(used_pct)) +
                           "%)",
              colors);
    DetailRow("available", FormatSize(mem.available_mib), colors);
    DetailRow("swap",
              FormatSize(mem.swap_used_mib) + " / " + FormatSize(mem.swap_total_mib) +
                  (mem.zram_active ? " (zram)" : ""),
              colors);
    ImGui::NewLine();
    DrawTopConsumers(procs);
}

} // namespace

void DrawMemTab(IDataSource& data, const ThemeColors& colors) {
    const MemSample mem = data.GetMem();
    const std::span<const ProcessSample> procs = data.TopProcesses();
    const float used_pct =
        mem.total_mib > 0.0f ? mem.used_mib * 100.0f / mem.total_mib : 0.0f;

    // Headline (SPEC §6 top band).
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_bright);
    ImGui::PushFont(nullptr, kBaseFontSize * 2.2f);
    ImGui::Text("%.0f%%", used_pct);
    ImGui::PopFont();
    ImGui::PopStyleColor();
    const std::string used_str = FormatSize(mem.used_mib);
    const std::string total_str = FormatSize(mem.total_mib);
    const std::string swap_used_str = FormatSize(mem.swap_used_mib);
    const std::string swap_total_str = FormatSize(mem.swap_total_mib);
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::Text("%s / %s \xc2\xb7 swap %s / %s%s", used_str.c_str(), total_str.c_str(),
                swap_used_str.c_str(), swap_total_str.c_str(),
                mem.zram_active ? " (zram)" : "");
    ImGui::PopStyleColor();

    // Middle band: RAM used % (filled) + swap % (thin).
    std::vector<widgets::GraphSeries> series;
    const std::span<const float> used_hist = data.MemUsedHistory();
    const std::span<const float> swap_hist = data.MemSwapHistory();
    series.push_back(widgets::GraphSeries{.label = "RAM",
                                          .samples = used_hist.data(),
                                          .count = static_cast<int>(used_hist.size()),
                                          .color = colors.mem,
                                          .filled = true,
                                          .line_weight = 2.0f});
    series.push_back(widgets::GraphSeries{
        .label = "swap",
        .samples = swap_hist.data(),
        .count = static_cast<int>(swap_hist.size()),
        .color = ImVec4(colors.mem.x, colors.mem.y, colors.mem.z, 0.55f),
        .filled = false,
        .line_weight = 1.0f});

    // Layout: portrait stacks graph over details; landscape side by side.
    const bool landscape = IsLandscape();
    const ImVec2 rest = ImGui::GetContentRegionAvail();
    if (landscape) {
        const float graph_w = rest.x * 0.62f - ImGui::GetStyle().ItemSpacing.x;
        ImGui::BeginChild("##mem_graph", ImVec2(graph_w, rest.y));
        widgets::DrawHistoryGraph("##mem_history", series, {.y_unit = "%"});
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##mem_details", ImVec2(0.0f, rest.y));
        DrawDetailsBody(mem, procs, colors);
        ImGui::EndChild();
    } else {
        ImGui::BeginChild("##mem_graph", ImVec2(rest.x, rest.y * 0.52f));
        widgets::DrawHistoryGraph("##mem_history", series, {.y_unit = "%"});
        ImGui::EndChild();
        ImGui::BeginChild("##mem_details", ImVec2(0.0f, 0.0f)); // fills the rest
        DrawDetailsBody(mem, procs, colors);
        ImGui::EndChild();
    }
}

} // namespace om::ui