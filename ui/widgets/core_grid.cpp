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
    ImPlot::PlotLine("##spark_line", scratch.data(), count, 1.0f, 0, spec);
    ImPlot::EndPlot();
}

// One grid cell (user spec 2026-12-23): a fixed-size child carrying the core
// number, its current FREQUENCY and LOAD percent readings, and the sparkline.
//
//   row 1:  "Core 3" (dim, left)            "42%" (accent, right)
//   row 2:  "1800 MHz" (dim, left)  /  "-"
//   below:  sanitized sparkline (fills the remaining height)
//
// The load percent is the primary reading (it is what the sparkline traces and
// what AccentForLoad colors), so it sits top-right; frequency is the secondary
// reading. Every value checks the SPEC §7 sentinel convention (negative /
// non-finite -> "-"); nothing is ever fabricated.
void DrawCoreCell(int core, const CoreGridConfig& cfg, float cell_w, float cell_h) {
    const ThemeColors& colors = *cfg.colors;
    ImGui::PushID(core);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.panel_bg);
    ImGui::BeginChild("##core_cell", ImVec2(cell_w, cell_h), ImGuiChildFlags_None);

    // Current load percent: finite and >= 0 per the IDataSource convention.
    float cur = -1.0f;
    bool cur_ok = false;
    if (core < static_cast<int>(cfg.current_percent.size())) {
        cur = cfg.current_percent[static_cast<size_t>(core)];
        cur_ok = std::isfinite(cur) && cur >= 0.0f;
    }
    // Current frequency (MHz), aligned to core_count like current_percent.
    float mhz = -1.0f;
    if (core < static_cast<int>(cfg.per_core_freq_mhz.size())) {
        mhz = cfg.per_core_freq_mhz[static_cast<size_t>(core)];
    }

    const std::string label = CoreCellLabelText(core);
    const std::string load_text = CoreCellLoadText(cur);
    const std::string freq_text = CoreCellFreqText(mhz);

    const float font_size = om::ui::kBaseFontSize * kCellLabelScale;
    ImGui::PushFont(nullptr, font_size);

    // Row 1: core number (left) + load percent (right, load-colored).
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted(label.data(), label.data() + label.size());
    ImGui::PopStyleColor();
    ImGui::SameLine();
    const float load_w = ImGui::CalcTextSize(load_text.c_str()).x;
    const float right_x = cell_w - kCellPadding - load_w;
    if (right_x > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(right_x);
    ImGui::PushStyleColor(ImGuiCol_Text,
                          cur_ok ? AccentForLoad(cur, colors) : colors.text_dim);
    ImGui::TextUnformatted(load_text.data(), load_text.data() + load_text.size());
    ImGui::PopStyleColor();

    // Row 2: frequency reading (dim). Skipped only when the cell is too short
    // to fit a second text row without starving the sparkline.
    if (cell_h >= 3.0f * (font_size + ImGui::GetStyle().ItemSpacing.y)) {
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::TextUnformatted(freq_text.data(), freq_text.data() + freq_text.size());
        ImGui::PopStyleColor();
    }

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

CoreGridPlan PlanCoreGrid(int cores, float avail_w, float avail_h, float aspect,
                          int columns) {
    if (cores <= 0 || avail_w <= 0.0f || avail_h <= 0.0f || !(aspect > 0.0f))
        return {};
    // User spec 2026-12-23: TWO columns by default (one for a single core),
    // as many rows as needed. An explicit `columns` (> 0) overrides the
    // default — the headroom for tablets / many-core devices / NPU-GPU reuse —
    // clamped to [1, cores]. Rows simply overflow and scroll; the planner no
    // longer compresses cells to fit avail_h.
    int cols;
    if (columns > 0) {
        cols = std::min(columns, cores);
    } else {
        cols = (cores == 1) ? 1 : 2;
    }
    cols = std::max(1, std::min(cols, cores));
    const int rows = (cores + cols - 1) / cols;
    return {cols, rows};
}

std::string CoreCellLabelText(int core) {
    // "Core " + the core number. The grid only ever passes a valid cell index
    // (0..core_count-1), but a negative would be a caller bug — render it
    // honestly rather than crash.
    char buf[24]; // "Core " + INT_MAX digits + NUL
    std::snprintf(buf, sizeof(buf), "Core %d", core);
    return std::string(buf);
}

std::string CoreCellFreqText(float mhz) {
    if (std::isfinite(mhz) && mhz >= 0.0f) {
        char buf[32]; // worst case: %.0f of FLT_MAX + " MHz" + NUL
        std::snprintf(buf, sizeof(buf), "%.0f MHz", mhz);
        return std::string(buf);
    }
    return "-";
}

std::string CoreCellLoadText(float percent) {
    if (std::isfinite(percent) && percent >= 0.0f) {
        char buf[16]; // worst case: "100%" + NUL
        std::snprintf(buf, sizeof(buf), "%.0f%%", std::min(percent, 100.0f));
        return std::string(buf);
    }
    return "-";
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
        PlanCoreGrid(cfg.core_count, avail.x, avail.y, cfg.cell_aspect, cfg.columns);
    const float spacing_x = ImGui::GetStyle().ItemSpacing.x;
    const float cell_w =
        (avail.x - spacing_x * (plan.cols - 1)) / static_cast<float>(plan.cols);
    // Cells keep the target aspect (user spec: "smaller per-core graphs");
    // they are NOT compressed to fit avail_h — when the rows overflow the
    // region, the hosting child window scrolls instead.
    const float cell_h = cell_w / cfg.cell_aspect;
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