// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CPU tab (SPEC §6, user layout update 2026-12-20): headline total + dim meta
// sub-line + ONE smaller, longer total-load window + a responsive grid of
// small per-core history graphs (replacing the old per-core bar rows) + the
// detail rows (governor / max freq / temp). Consumes IDataSource only.
//
// SPEC §7 degradation (also fixes the issue #9 leaks in this tab): every
// formatted value checks the sentinel convention (negative / non-finite =
// unavailable) and renders "-" instead of leaking "-1.0%" / "-1.00"; a zero
// core count degrades the grid to a placeholder, never fabricated cells.
#include "ui/tabs/tab_cpu.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ui/data_source.h"
#include "ui/tabs/tab_shell.h"
#include "ui/widgets/core_grid.h"
#include "ui/widgets/history_graph.h"

namespace om::ui {

namespace {

void DetailRow(std::string_view label, std::string_view value, const ThemeColors& colors) {
    std::string padded(label);
    while (padded.size() < 9) padded += ' ';
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted(padded.c_str(), padded.c_str() + padded.size());
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (value.empty()) value = "-"; // SPEC §7: empty/unavailable -> "-" (also guards null data())
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
    ImGui::TextUnformatted(value.data(), value.data() + value.size());
    ImGui::PopStyleColor();
}

// Load averages are NOT percentages (unbounded by definition), so only the
// sentinel convention applies: negative / non-finite -> "-" (issue #9: the
// old meta line printed "-1.00" for unavailable loads).
void FormatLoadOrDash(char* buf, size_t buf_size, float v) {
    if (std::isfinite(v) && v >= 0.0f) std::snprintf(buf, buf_size, "%.2f", v);
    else std::snprintf(buf, buf_size, "-");
}

void FormatFreqOrDash(char* buf, size_t buf_size, float mhz) {
    if (std::isfinite(mhz) && mhz >= 0.0f) std::snprintf(buf, buf_size, "%.0f MHz", mhz);
    else std::snprintf(buf, buf_size, "-");
}

void FormatTempOrDash(char* buf, size_t buf_size, float c) {
    if (std::isfinite(c) && c >= 0.0f)
        std::snprintf(buf, buf_size, "%.1f \xc2\xb0" "C", c); // °C (0xB0 is in the default glyph ranges)
    else
        std::snprintf(buf, buf_size, "-");
}

// Headline band (kept per user spec): big total percentage + dim meta
// sub-line (load / cores / freq / temp).
void DrawHeadlineBand(const CpuSample& cpu, int core_count, const ThemeColors& colors) {
    char total_buf[48]; // worst case: %.1f of FLT_MAX + "%%" + NUL
    if (std::isfinite(cpu.total_percent) && cpu.total_percent >= 0.0f)
        std::snprintf(total_buf, sizeof(total_buf), "%.1f%%",
                      std::min(cpu.total_percent, 100.0f));
    else
        std::snprintf(total_buf, sizeof(total_buf), "-"); // issue #9: no "-1.0%"

    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_bright);
    ImGui::PushFont(nullptr, kBaseFontSize * 2.2f);
    ImGui::TextUnformatted(total_buf);
    ImGui::PopFont();
    ImGui::PopStyleColor();

    char load1_buf[48]; // worst case: %.2f of FLT_MAX + NUL
    char load5_buf[48];
    char load15_buf[48];
    FormatLoadOrDash(load1_buf, sizeof(load1_buf), cpu.load_1);
    FormatLoadOrDash(load5_buf, sizeof(load5_buf), cpu.load_5);
    FormatLoadOrDash(load15_buf, sizeof(load15_buf), cpu.load_15);
    char freq_buf[48]; // worst case: %.0f of FLT_MAX + " MHz" + NUL
    FormatFreqOrDash(freq_buf, sizeof(freq_buf), cpu.max_freq_mhz);
    char temp_buf[48]; // worst case: %.1f of FLT_MAX + " °C" + NUL
    FormatTempOrDash(temp_buf, sizeof(temp_buf), cpu.max_temp_c);
    char cores_buf[24]; // worst case: INT_MAX digits + " cores" + NUL
    if (core_count > 0) std::snprintf(cores_buf, sizeof(cores_buf), "%d cores", core_count);
    else std::snprintf(cores_buf, sizeof(cores_buf), "-"); // CoreCount()==0: unavailable

    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::Text("load %s / %s / %s \xc2\xb7 %s \xc2\xb7 freq %s \xc2\xb7 temp %s", load1_buf,
                load5_buf, load15_buf, cores_buf, freq_buf, temp_buf);
    ImGui::PopStyleColor();
}

// Detail rows (kept per user spec): governor / max freq / temp. `inline_row`
// chains the three groups onto ONE line (landscape wide strip); otherwise
// they stack (portrait bottom block).
void DrawDetailRows(const CpuSample& cpu, const ThemeColors& colors, bool inline_row) {
    char freq_buf[48]; // worst case: %.0f of FLT_MAX + " MHz" + NUL
    FormatFreqOrDash(freq_buf, sizeof(freq_buf), cpu.max_freq_mhz);
    char temp_buf[48]; // worst case: %.1f of FLT_MAX + " °C" + NUL
    FormatTempOrDash(temp_buf, sizeof(temp_buf), cpu.max_temp_c);
    const std::string_view governor = cpu.governor.empty() ? "-" : cpu.governor;
    if (!inline_row) {
        DetailRow("governor", governor, colors);
        DetailRow("max freq", freq_buf, colors);
        DetailRow("temp", temp_buf, colors);
        return;
    }
    // Inline: label/value groups separated by the normal item spacing.
    DetailRow("governor", governor, colors);
    ImGui::SameLine();
    DetailRow("max freq", freq_buf, colors);
    ImGui::SameLine();
    DetailRow("temp", temp_buf, colors);
}

} // namespace

void DrawCpuTab(IDataSource& data, const ThemeColors& colors) {
    const CpuSample cpu = data.GetCpu();
    const int cores = data.CoreCount();
    const bool landscape = IsLandscape();

    // Per-core history views, collected once per frame (the grid widget
    // consumes the spans within this frame; the data source keeps them alive
    // per the IDataSource contract).
    std::vector<std::span<const float>> core_histories;
    core_histories.reserve(cores > 0 ? static_cast<size_t>(cores) : 0);
    for (int c = 0; c < cores; ++c) core_histories.push_back(data.CpuCoreHistory(c));

    widgets::CoreGridConfig grid_cfg{
        .core_count = cores,
        .core_histories = core_histories,
        .current_percent = cpu.per_core_percent,
        .colors = &colors,
    };

    // Total-load series: the aggregate only. Per-core traces moved out of
    // this graph into the grid (user spec: cores are no longer overlaid on
    // the main load / listed as separate rows below it).
    std::vector<widgets::GraphSeries> total_series;
    const std::span<const float> total_hist = data.CpuTotalHistory();
    total_series.push_back(widgets::GraphSeries{.label = "CPU",
                                                .samples = total_hist.data(),
                                                .count = static_cast<int>(total_hist.size()),
                                                .color = colors.cpu,
                                                .filled = true,
                                                .line_weight = 2.0f});

    DrawHeadlineBand(cpu, cores, colors);

    const ImVec2 rest = ImGui::GetContentRegionAvail();
    const float spacing_y = ImGui::GetStyle().ItemSpacing.y;
    const float line_h = ImGui::GetFontSize() + spacing_y;
    // Detail strip: three stacked rows (portrait) or one inline row
    // (landscape wide strip).
    const float details_h = landscape ? line_h : 3.0f * line_h;
    // Total-load window: one smaller, longer graph (~20-25% of the remaining
    // content height; landscape gets a slightly larger share because its
    // grid band is wider and shorter).
    const float total_h =
        std::clamp(rest.y * (landscape ? 0.25f : 0.22f), 70.0f, std::max(70.0f, rest.y - details_h));
    const float grid_h = std::max(0.0f, rest.y - total_h - details_h - 2.0f * spacing_y);

    ImGui::BeginChild("##cpu_graph", ImVec2(rest.x, total_h));
    widgets::DrawHistoryGraph("##cpu_history", total_series, {.y_unit = "%"});
    ImGui::EndChild();
    ImGui::BeginChild("##cpu_grid", ImVec2(rest.x, grid_h));
    widgets::DrawCoreGrid("##core_grid", grid_cfg);
    ImGui::EndChild();
    DrawDetailRows(cpu, colors, landscape);
}

} // namespace om::ui