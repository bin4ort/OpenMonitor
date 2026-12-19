// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_cpu.h"

#include <algorithm>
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
    if (value.empty()) value = "-"; // SPEC §7: empty/unavailable -> "-" (also guards null data())
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
    ImGui::TextUnformatted(value.data(), value.data() + value.size());
    ImGui::PopStyleColor();
}

// Per-core load bars in a grid (btop-like), colored by load threshold.
// Row layout: "C0 [bar] 33%" — core index label, one bar, one percentage.
// ProgressBar's built-in overlay is suppressed with an empty-string overlay:
// passing nullptr makes ImGui append its own default "NN%" right after the
// fill, which duplicated the value next to ours (the duplicated-labels fix).
void DrawPerCoreBars(const CpuSample& cpu, const ThemeColors& colors, int per_row) {
    const int cores = static_cast<int>(cpu.per_core_percent.size());
    if (cores <= 0) return;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float cell_w = (avail_w / static_cast<float>(per_row)) - ImGui::GetStyle().ItemSpacing.x;
    // Fixed-width slots so the columns line up: widest core label + "100%".
    char widest[8];
    std::snprintf(widest, sizeof(widest), "C%d", cores - 1);
    const float label_w = ImGui::CalcTextSize(widest).x;
    const float pct_w = ImGui::CalcTextSize("100%").x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float bar_w = std::max(24.0f, cell_w - label_w - pct_w - 2.0f * spacing);
    for (int c = 0; c < cores; ++c) {
        if (c > 0) {
            if (c % per_row == 0) ImGui::NewLine();
            else ImGui::SameLine();
        }
        ImGui::PushID(c);
        char label[8];
        std::snprintf(label, sizeof(label), "C%d", c);
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::TextUnformatted(label);
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::PushItemWidth(bar_w);
        const float pct = cpu.per_core_percent[static_cast<size_t>(c)];
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, AccentForLoad(pct, colors));
        ImGui::ProgressBar(pct / 100.0f, ImVec2(0.0f, 0.0f), ""); // no built-in overlay text
        ImGui::PopStyleColor();
        ImGui::PopItemWidth();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
        ImGui::Text("%3.0f%%", pct);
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
    DetailRow("governor", cpu.governor.empty() ? "-" : cpu.governor, colors);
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
        // Details height adapts to the core count: one bar row per `per_row`
        // cores, plus the separator and the 3 detail rows (governor / max
        // freq / temp). NewLine() after a populated line still consumes one
        // text line, so count FOUR line-heights after the bars — counting
        // three under-provisioned the child and clipped the temp row (the
        // nav-bar inset then exposed the overflow as a scroll cutoff).
        const int cores = data.CoreCount();
        const int bar_rows = (cores + 4 - 1) / 4; // per_row = 4 in portrait
        const float bar_row_h = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
        const float line_h = ImGui::GetFontSize() + ImGui::GetStyle().ItemSpacing.y;
        const float details_h =
            static_cast<float>(bar_rows) * bar_row_h + 4.0f * line_h + 32.0f;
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