// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_cpu.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "ui/data_source.h"
#include "ui/tabs/tab_shell.h"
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
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
    ImGui::TextUnformatted(value.data(), value.data() + value.size());
    ImGui::PopStyleColor();
}

// Per-core load bars in a grid (btop-like), colored by load threshold.
void DrawPerCoreBars(const CpuSample& cpu, const ThemeColors& colors, int per_row) {
    const int cores = static_cast<int>(cpu.per_core_percent.size());
    if (cores <= 0) return;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float cell_w = (avail_w / static_cast<float>(per_row)) - ImGui::GetStyle().ItemSpacing.x;
    for (int c = 0; c < cores; ++c) {
        if (c > 0) {
            if (c % per_row == 0) ImGui::NewLine();
            else ImGui::SameLine();
        }
        ImGui::PushID(c);
        ImGui::PushItemWidth(cell_w - 44.0f);
        const float pct = cpu.per_core_percent[static_cast<size_t>(c)];
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, AccentForLoad(pct, colors));
        ImGui::ProgressBar(pct / 100.0f, ImVec2(0.0f, 0.0f), nullptr);
        ImGui::PopStyleColor();
        ImGui::PopItemWidth();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::Text("%3.0f", pct);
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
}

void DrawDetailsBody(const CpuSample& cpu, const ThemeColors& colors, int per_row) {
    DrawPerCoreBars(cpu, colors, per_row);
    ImGui::NewLine();
    char freq_buf[24];
    std::snprintf(freq_buf, sizeof(freq_buf), cpu.max_freq_mhz >= 0.0f ? "%.0f MHz" : "-",
                  cpu.max_freq_mhz);
    char temp_buf[24];
    std::snprintf(temp_buf, sizeof(temp_buf), cpu.max_temp_c >= 0.0f ? "%.1f \xc2\xb0" "C" : "-",
                  cpu.max_temp_c); // °C (0xB0 is in the default glyph ranges)
    DetailRow("governor", cpu.governor, colors);
    DetailRow("max freq", freq_buf, colors);
    DetailRow("temp", temp_buf, colors);
}

} // namespace

void DrawCpuTab(IDataSource& data, const ThemeColors& colors) {
    const CpuSample cpu = data.GetCpu();
    const bool landscape = IsLandscape();

    // Headline (SPEC §6 top band): big total, dim meta line. Unavailable
    // values render as "-" (SPEC §7 degradation).
    char freq_buf[24];
    std::snprintf(freq_buf, sizeof(freq_buf), cpu.max_freq_mhz >= 0.0f ? "%.0f MHz" : "-",
                  cpu.max_freq_mhz);
    char temp_buf[24];
    std::snprintf(temp_buf, sizeof(temp_buf), cpu.max_temp_c >= 0.0f ? "%.1f \xc2\xb0" "C" : "-",
                  cpu.max_temp_c);

    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_bright);
    ImGui::PushFont(nullptr, kBaseFontSize * 2.2f);
    ImGui::Text("%.1f%%", cpu.total_percent);
    ImGui::PopFont();
    ImGui::PopStyleColor();
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::Text("load %.2f / %.2f / %.2f \xc2\xb7 %d cores \xc2\xb7 freq %s \xc2\xb7 temp %s",
                cpu.load_1, cpu.load_5, cpu.load_15, data.CoreCount(), freq_buf, temp_buf);
    ImGui::PopStyleColor();

    // Middle band: total history (filled) + per-core lines (thin, dimmed).
    std::vector<widgets::GraphSeries> series;
    series.reserve(static_cast<size_t>(data.CoreCount()) + 1);
    const std::span<const float> total_hist = data.CpuTotalHistory();
    series.push_back(widgets::GraphSeries{.label = "CPU",
                                          .samples = total_hist.data(),
                                          .count = static_cast<int>(total_hist.size()),
                                          .color = colors.cpu,
                                          .filled = true,
                                          .line_weight = 2.0f});
    std::vector<std::string> core_labels;
    core_labels.reserve(static_cast<size_t>(data.CoreCount()));
    for (int c = 0; c < data.CoreCount(); ++c) {
        core_labels.push_back("C" + std::to_string(c));
        const std::span<const float> hist = data.CpuCoreHistory(c);
        series.push_back(widgets::GraphSeries{
            .label = core_labels.back(),
            .samples = hist.data(),
            .count = static_cast<int>(hist.size()),
            .color = ImVec4(colors.cpu.x, colors.cpu.y, colors.cpu.z, 0.45f),
            .filled = false,
            .line_weight = 1.0f});
    }

    // Layout: portrait stacks graph over details; landscape puts them side by
    // side (SPEC §6).
    const ImVec2 rest = ImGui::GetContentRegionAvail();
    if (landscape) {
        const float graph_w = rest.x * 0.62f - ImGui::GetStyle().ItemSpacing.x;
        ImGui::BeginChild("##cpu_graph", ImVec2(graph_w, rest.y));
        widgets::DrawHistoryGraph("##cpu_history", series, {.y_unit = "%"});
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##cpu_details", ImVec2(0.0f, rest.y));
        DrawDetailsBody(cpu, colors, 2);
        ImGui::EndChild();
    } else {
        // Details height adapts to the core count (bar rows + 3 detail rows).
        const int cores = data.CoreCount();
        const int bar_rows = (cores + 4 - 1) / 4; // per_row = 4 in portrait
        const float bar_row_h = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
        const float line_h = ImGui::GetFontSize() + ImGui::GetStyle().ItemSpacing.y;
        const float details_h =
            static_cast<float>(bar_rows) * bar_row_h + 3.0f * line_h + 24.0f;
        ImGui::BeginChild("##cpu_graph",
                          ImVec2(rest.x, rest.y - details_h - ImGui::GetStyle().ItemSpacing.y));
        widgets::DrawHistoryGraph("##cpu_history", series, {.y_unit = "%"});
        ImGui::EndChild();
        ImGui::BeginChild("##cpu_details", ImVec2(0.0f, details_h));
        DrawDetailsBody(cpu, colors, 4);
        ImGui::EndChild();
    }
}

} // namespace om::ui