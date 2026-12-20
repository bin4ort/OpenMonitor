// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/widgets/core_grid.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "implot.h"

#include "ui/widgets/graph_sanitize.h"

namespace om::ui::widgets {

namespace {

constexpr float kCellPadding = 3.0f;     ///< child content inset (WindowPadding)
constexpr float kCellLabelScale = 0.72f; ///< tiny cell text vs kBaseFontSize
constexpr float kMinCellSide = 8.0f;     ///< below this a cell is not drawn

// Sparkline for one cell: no axes/ticks/labels/frame, fixed 0..100 percent
// range, right-aligned sample-index domain (same conventions as
// DrawHistoryGraph, minus the chrome). Samples are sanitized first (issue
// #9): sentinels/out-of-range -> NaN gaps via ImPlotLineFlags_SkipNaN; the
// leading-run hold-fill keeps every rendered vertex finite.
void DrawCellSparkline(const float* samples, int count, float height, ImVec4 color) {
    if (samples == nullptr || count <= 0 || height <= 4.0f) return;
    thread_local std::vector<float> scratch; // consumed synchronously by ImPlot
    scratch.resize(static_cast<size_t>(count));
    SanitizeLineSamples(samples, count, 0.0f, 100.0f, scratch.data());

    ImPlotFlags flags = ImPlotFlags_NoTitle | ImPlotFlags_NoLegend |
                        ImPlotFlags_NoInputs | ImPlotFlags_NoMenus |
                        ImPlotFlags_NoMouseText | ImPlotFlags_NoFrame;
    if (!ImPlot::BeginPlot("##spark", ImVec2(-1.0f, height), flags)) return;
    ImPlot::SetupAxis(ImAxis_X1, nullptr,
                      ImPlotAxisFlags_NoDecorations | ImPlotAxisFlags_NoGridLines);
    ImPlot::SetupAxis(ImAxis_Y1, nullptr,
                      ImPlotAxisFlags_NoDecorations | ImPlotAxisFlags_NoGridLines);
    ImPlot::SetupAxisLimits(ImAxis_Y1, 0.0f, 100.0f, ImPlotCond_Always);
    ImPlot::SetupAxisLimits(ImAxis_X1, 0.0f,
                            static_cast<float>(std::max(1, count - 1)),
                            ImPlotCond_Always);
    ImPlotSpec spec;
    spec.LineColor = color;
    spec.LineWeight = 1.25f;
    spec.Flags = ImPlotLineFlags_SkipNaN;
    ImPlot::PlotLine("##spark_line", scratch.data(), count, 1.0, 0, spec);
    ImPlot::EndPlot();
}

// One grid cell: fixed-size child with a tiny label row ("C7" + right-aligned
// current percent, SPEC §7 "-" when unavailable) and the sparkline filling
// the rest. Empty history -> empty plot area (label row only).
void DrawCoreCell(int core, const CoreGridConfig& cfg, float cell_w, float cell_h) {
    const ThemeColors& colors = *cfg.colors;
    ImGui::PushID(core);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.panel_bg);
    ImGui::BeginChild("##core_cell", ImVec2(cell_w, cell_h), ImGuiChildFlags_None);

    // Current value: finite and >= 0 per the IDataSource convention.
    float cur = -1.0f;
    bool cur_ok = false;
    if (core < static_cast<int>(cfg.current_percent.size())) {
        cur = cfg.current_percent[static_cast<size_t>(core)];
        cur_ok = std::isfinite(cur) && cur >= 0.0f;
    }

    char label[12];
    std::snprintf(label, sizeof(label), "C%d", core);
    char pct_buf[12];
    if (cur_ok) {
        std::snprintf(pct_buf, sizeof(pct_buf), "%.0f%%", std::min(cur, 100.0f));
    } else {
        std::snprintf(pct_buf, sizeof(pct_buf), "-");
    }

    const float font_size = om::ui::kBaseFontSize * kCellLabelScale;
    ImGui::PushFont(nullptr, font_size);
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::SameLine();
    // Right-align the percent at the cell's right edge (child-local coords).
    const float pct_w = ImGui::CalcTextSize(pct_buf).x;
    const float right_x = cell_w - kCellPadding - pct_w;
    if (right_x > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(right_x);
    ImGui::PushStyleColor(ImGuiCol_Text,
                          cur_ok ? AccentForLoad(cur, colors) : colors.text_dim);
    ImGui::TextUnformatted(pct_buf);
    ImGui::PopStyleColor();
    ImGui::PopFont();

    std::span<const float> hist;
    if (core < static_cast<int>(cfg.core_histories.size()))
        hist = cfg.core_histories[static_cast<size_t>(core)];
    if (!hist.empty()) {
        const ImVec4 line_color =
            cur_ok ? AccentForLoad(cur, colors)
                   : ImVec4(colors.cpu.x, colors.cpu.y, colors.cpu.z, 0.55f);
        const float spark_h = ImGui::GetContentRegionAvail().y;
        DrawCellSparkline(hist.data(), static_cast<int>(hist.size()), spark_h,
                          line_color);
    }

    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopID();
}

} // namespace

CoreGridPlan PlanCoreGrid(int cores, float avail_w, float avail_h, float aspect) {
    if (cores <= 0 || avail_w <= 0.0f || avail_h <= 0.0f || !(aspect > 0.0f))
        return {};
    // Smallest column count whose cells all fit at the target aspect => the
    // largest readable cells (4 cores in a portrait phone area -> 2x2, a
    // single core -> 1x1, 24 cores in a wide landscape band -> ~8x3).
    for (int cols = 1; cols <= cores; ++cols) {
        const int rows = (cores + cols - 1) / cols;
        const float cell_w = avail_w / static_cast<float>(cols);
        const float cell_h = cell_w / aspect;
        if (static_cast<float>(rows) * cell_h <= avail_h) return {cols, rows};
    }
    // Area too short for one full-aspect row: single row, compressed cells.
    return {cores, 1};
}

void DrawCoreGrid(const char* id, const CoreGridConfig& cfg) {
    ImGui::PushID(id != nullptr ? id : "core_grid");

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (cfg.core_count <= 0 || cfg.colors == nullptr || avail.x <= 0.0f ||
        avail.y <= 0.0f) {
        // Graceful empty state (SPEC §7): dim centered placeholder, never
        // fabricated cells. A zero core count is the first tick / an
        // unavailable collector, not an error worth alarming over.
        if (cfg.colors != nullptr && avail.x > 0.0f && avail.y > 0.0f) {
            static const char kMsg[] = "per-core data unavailable";
            const ImVec2 text_size = ImGui::CalcTextSize(kMsg);
            ImGui::PushStyleColor(ImGuiCol_Text, cfg.colors->text_dim);
            ImGui::SetCursorPosX(
                ImGui::GetCursorPosX() + std::max(0.0f, (avail.x - text_size.x) * 0.5f));
            ImGui::TextUnformatted(kMsg);
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
        return;
    }

    const CoreGridPlan plan =
        PlanCoreGrid(cfg.core_count, avail.x, avail.y, cfg.cell_aspect);
    const float spacing_x = ImGui::GetStyle().ItemSpacing.x;
    const float spacing_y = ImGui::GetStyle().ItemSpacing.y;
    const float cell_w =
        (avail.x - spacing_x * (plan.cols - 1)) / static_cast<float>(plan.cols);
    const float cell_h =
        (avail.y - spacing_y * (plan.rows - 1)) / static_cast<float>(plan.rows);
    if (cell_w <= kMinCellSide || cell_h <= kMinCellSide) {
        ImGui::PopID(); // degenerate area: degrade, don't fabricate cells
        return;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kCellPadding, kCellPadding));
    for (int c = 0; c < cfg.core_count; ++c) {
        if (c > 0) {
            if (c % plan.cols == 0) ImGui::NewLine();
            else ImGui::SameLine();
        }
        DrawCoreCell(c, cfg, cell_w, cell_h);
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
}

} // namespace om::ui::widgets