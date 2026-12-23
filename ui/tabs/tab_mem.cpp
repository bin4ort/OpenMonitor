// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// MEM tab (SPEC §6): headline used-% + used size, RAM/swap history graph,
// condensed detail rows. Reworked 2026-12-23 per the user bug report:
//  - headline is now "62% (4.69 GiB Used)" -- the used value appended to the
//    counter, unit following the GB/GiB settings toggle; the redundant
//    "used / total - swap ..." subline is gone (its figures live in the
//    detail rows);
//  - detail rows condensed from 1 column x 4 rows into 2 rows x 2 columns,
//    with the missing percentages added (available, swap);
//  - percent-scale overlap fix: ImPlot centers the extreme y-tick labels
//    ("100" top, "0" bottom) on the plot-rect edges; the plot rect nearly
//    fills the graph child window, so without vertical clearance those
//    labels are cut by the child window's clip and crowd the headline above
//    (overflow grows with UI scale: ~3 px at 2.625, ~10 px at 4.0). The plot
//    is now inset by ~0.6 label heights top and bottom so the scale fits;
//  - the top-consumers list is replaced by centered middle text: on Android
//    (hidepid=2) the process list can only ever show the monitor app itself
//    (user: "the Process list only lists the monitor app both in MEM and
//    PROC"), so per the UI policy an unsupported process view must not
//    render a misleading own-app-only list (SPEC §7 graceful degradation).
#include "ui/tabs/tab_mem.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "imgui.h"

#include "ui/data_source.h"
#include "ui/mem_format.h"
#include "ui/tabs/tab_shell.h"
#include "ui/theme.h"
#include "ui/widgets/history_graph.h"

namespace om::ui {

namespace {

// Greedy word wrap at max_w pixels; words longer than max_w stay intact on
// their own line. Returns views into `text`.
std::vector<std::string_view> WrapWords(std::string_view text, float max_w) {
    std::vector<std::string_view> lines;
    if (text.empty()) {
        lines.emplace_back();
        return lines;
    }
    if (max_w <= 0.0f) {
        lines.push_back(text);
        return lines;
    }
    const size_t n = text.size();
    size_t i = 0;
    while (i < n) {
        while (i < n && text[i] == ' ') ++i; // spaces between lines
        if (i >= n) break;
        size_t line_start = i;
        size_t line_end = i; // exclusive end of the fitted chunk
        while (i < n) {
            while (i < n && text[i] == ' ') ++i; // spaces between words
            if (i >= n) break;
            while (i < n && text[i] != ' ') ++i;
            const size_t word_end = i;
            const std::string_view chunk(text.data() + line_start, word_end - line_start);
            const bool fits =
                ImGui::CalcTextSize(chunk.data(), chunk.data() + chunk.size()).x <= max_w;
            if (!fits && line_end > line_start) break; // line full; word starts next
            line_end = word_end;
            if (!fits) break; // word alone exceeds max_w: keep it intact
        }
        lines.push_back(text.substr(line_start, line_end - line_start));
        i = line_end; // always > line_start: progress guaranteed
    }
    return lines;
}

// One cell of the condensed 2x2 detail grid: dim label + value, wrapped to
// the column width so nothing crosses into the neighbouring column at any UI
// scale (two half-width columns overflow at high scale where the old single
// column did not). The value sits inline when its longest word fits beside
// the label; otherwise it stacks under the label at full column width.
void DrawDetailCell(std::string_view label, std::string_view value, float max_w,
                    const ThemeColors& colors) {
    if (value.empty()) value = "-"; // SPEC §7 guard (kept from DetailRow)

    // Cell origin, captured BEFORE any item: after ANY Text item ImGui
    // resets the cursor X to the window indent start, so stacked value lines
    // must be pinned back to the cell's own X (otherwise a right-column cell
    // would draw its value at the left-column position -- overlapping text
    // at high UI scale).
    const float cell_x = ImGui::GetCursorPosX();

    std::string padded(label);
    while (padded.size() < 10) padded += ' ';
    const float label_w =
        ImGui::CalcTextSize(padded.data(), padded.data() + padded.size()).x;
    const float spacing_x = ImGui::GetStyle().ItemSpacing.x;

    float longest_word_w = 0.0f;
    for (size_t i = 0; i < value.size();) {
        while (i < value.size() && value[i] == ' ') ++i; // spaces between words
        if (i >= value.size()) break;
        const size_t word_start = i;
        while (i < value.size() && value[i] != ' ') ++i;
        longest_word_w = std::max(
            longest_word_w,
            ImGui::CalcTextSize(value.data() + word_start, value.data() + i).x);
    }

    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted(padded.data(), padded.data() + padded.size());
    ImGui::PopStyleColor();

    const float inline_w = max_w - label_w - spacing_x;
    if (inline_w >= longest_word_w) {
        ImGui::SameLine();
        const float value_x = ImGui::GetCursorPosX();
        const auto lines = WrapWords(value, inline_w);
        for (size_t l = 0; l < lines.size(); ++l) {
            if (l > 0) {
                ImGui::NewLine();
                ImGui::SetCursorPosX(value_x);
            }
            ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
            ImGui::TextUnformatted(lines[l].data(), lines[l].data() + lines[l].size());
            ImGui::PopStyleColor();
        }
    } else {
        const auto lines = WrapWords(value, max_w);
        for (const std::string_view& line : lines) {
            ImGui::SetCursorPosX(cell_x);
            ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
            ImGui::TextUnformatted(line.data(), line.data() + line.size());
            ImGui::PopStyleColor();
        }
    }
}

// One row of the 2x2 grid: two cells side by side; the row is as tall as its
// taller cell (manual placement -- ImGui::Columns offers no per-cell wrap).
void DrawDetailGridRow(std::string_view l0, std::string_view v0, std::string_view l1,
                       std::string_view v1, float col_w, const ThemeColors& colors) {
    const float x0 = ImGui::GetCursorPosX();
    const float y0 = ImGui::GetCursorPosY();
    DrawDetailCell(l0, v0, col_w, colors);
    const float y_after0 = ImGui::GetCursorPosY();
    ImGui::SetCursorPosX(x0 + col_w + ImGui::GetStyle().ItemSpacing.x);
    ImGui::SetCursorPosY(y0);
    DrawDetailCell(l1, v1, col_w, colors);
    const float y_after1 = ImGui::GetCursorPosY();
    ImGui::SetCursorPosY(std::max(y_after0, y_after1));
}

// Graph with vertical clearance for the extreme y-tick labels (see file
// header: the reported percent-scale overlap). Inset the plot by ~0.6 label
// heights top and bottom so "100"/"0" always fit inside the child window.
void DrawMemGraph(std::span<const widgets::GraphSeries> series) {
    const float clearance = ImGui::CalcTextSize("100").y * 0.6f + 2.0f;
    ImGui::Dummy(ImVec2(0.0f, clearance));
    const float h = ImGui::GetContentRegionAvail().y - clearance;
    if (h > 0.0f) {
        widgets::DrawHistoryGraph("##mem_history", series, {.y_unit = "%", .height = h});
    }
}

// Centered middle text where the top-consumers list used to be. On Android
// (hidepid=2) TopProcesses() can only ever return the monitor app itself
// (user: "the Process list only lists the monitor app both in MEM and PROC");
// per the UI policy an unsupported process view must not show a misleading
// own-app-only list. SPEC §7 graceful degradation: no crash, honest state.
void DrawProcessListNotice(const ThemeColors& colors) {
    static const char kMsg[] = "process list is not supported on your device";
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    const ImVec2 ts = ImGui::CalcTextSize(kMsg);
    if (ts.x <= avail.x) {
        // Single line: centered in the remaining area.
        if (avail.y > ts.y)
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (avail.y - ts.y) * 0.5f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (avail.x - ts.x) * 0.5f));
        ImGui::TextUnformatted(kMsg);
    } else {
        // Too wide (high UI scale, narrow screen): wrap, center each line,
        // center the block vertically in the remaining area.
        const auto lines = WrapWords(kMsg, avail.x);
        const float line_h = ImGui::GetTextLineHeight() + ImGui::GetStyle().ItemSpacing.y;
        const float block_h = static_cast<float>(lines.size()) * line_h;
        if (avail.y > block_h)
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (avail.y - block_h) * 0.5f);
        for (const std::string_view& line : lines) {
            const float lw = ImGui::CalcTextSize(line.data(), line.data() + line.size()).x;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (avail.x - lw) * 0.5f));
            ImGui::TextUnformatted(line.data(), line.data() + line.size());
        }
    }
    ImGui::PopStyleColor();
}

// Headline: "62% (4.69 GiB Used)" -- the used value appended to the main
// percentage counter, unit following the GB/GiB toggle. Sentinel (SPEC §7):
// unavailable used/total -> "-" alone. The font shrinks to fit the line
// rather than let the parenthetical overflow into the graph below; quantized
// to 0.1 px steps so font bakes stay bounded, floored at body size.
void DrawHeadline(const MemSample& mem, const ThemeColors& colors) {
    const bool total_ok = std::isfinite(mem.total_mib) && mem.total_mib > 0.0f;
    const bool used_ok = std::isfinite(mem.used_mib) && mem.used_mib >= 0.0f;
    const float used_pct =
        (total_ok && used_ok) ? mem.used_mib * 100.0f / mem.total_mib : -1.0f;

    std::string headline;
    if (used_pct >= 0.0f) {
        headline = memfmt::FormatPercent(used_pct) + " (" +
                   memfmt::FormatMib(mem.used_mib, memfmt::ActiveUnit()) + " Used)";
    } else {
        headline = "-";
    }

    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_bright);
    float font_size = kBaseFontSize * 2.2f;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    ImGui::PushFont(nullptr, font_size);
    const float text_w =
        ImGui::CalcTextSize(headline.data(), headline.data() + headline.size()).x;
    if (text_w > avail_w && avail_w > 0.0f && text_w > 0.0f) {
        ImGui::PopFont();
        font_size = std::max(
            kBaseFontSize,
            std::floor(font_size * (avail_w / text_w) * 10.0f) / 10.0f);
        ImGui::PushFont(nullptr, font_size);
    }
    ImGui::TextUnformatted(headline.data(), headline.data() + headline.size());
    ImGui::PopFont();
    ImGui::PopStyleColor();
}

void DrawDetailsBody(const MemSample& mem, const ThemeColors& colors) {
    const memfmt::Unit unit = memfmt::ActiveUnit();
    const bool total_ok = std::isfinite(mem.total_mib) && mem.total_mib > 0.0f;

    // Same strings as before, condensed into 2 rows x 2 columns, with the
    // missing percentages added (available, swap). Percentages go through
    // memfmt::FormatPercent (rounded) so headline and rows always agree.
    const std::string total_s = memfmt::FormatMib(mem.total_mib, unit);

    std::string used_s = memfmt::FormatMib(mem.used_mib, unit);
    const float used_pct =
        (total_ok && std::isfinite(mem.used_mib) && mem.used_mib >= 0.0f)
            ? mem.used_mib * 100.0f / mem.total_mib
            : -1.0f;
    if (used_pct >= 0.0f) used_s += " (" + memfmt::FormatPercent(used_pct) + ")";

    std::string avail_s = memfmt::FormatMib(mem.available_mib, unit);
    if (total_ok && std::isfinite(mem.available_mib) && mem.available_mib >= 0.0f)
        avail_s += " (" +
                   memfmt::FormatPercent(mem.available_mib * 100.0f / mem.total_mib) + ")";

    std::string swap_s = memfmt::FormatMib(mem.swap_used_mib, unit) + " / " +
                         memfmt::FormatMib(mem.swap_total_mib, unit);
    if (std::isfinite(mem.swap_total_mib) && mem.swap_total_mib > 0.0f &&
        std::isfinite(mem.swap_used_mib) && mem.swap_used_mib >= 0.0f)
        swap_s += " (" +
                  memfmt::FormatPercent(mem.swap_used_mib * 100.0f / mem.swap_total_mib) + ")";
    if (mem.zram_active) swap_s += " (zram)";

    // 2 rows x 2 columns, equal widths; cells wrap internally so nothing
    // crosses a column boundary at any UI scale.
    const float spacing_x = ImGui::GetStyle().ItemSpacing.x;
    const float col_w = (ImGui::GetContentRegionAvail().x - spacing_x) * 0.5f;
    DrawDetailGridRow("total", total_s, "used", used_s, col_w, colors);
    DrawDetailGridRow("available", avail_s, "swap", swap_s, col_w, colors);

    ImGui::NewLine();
    DrawProcessListNotice(colors);
}

} // namespace

void DrawMemTab(IDataSource& data, const ThemeColors& colors) {
    const MemSample mem = data.GetMem();

    // Headline band (SPEC §6 top): "62% (4.69 GiB Used)".
    DrawHeadline(mem, colors);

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
        DrawMemGraph(series);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##mem_details", ImVec2(0.0f, rest.y));
        DrawDetailsBody(mem, colors);
        ImGui::EndChild();
    } else {
        ImGui::BeginChild("##mem_graph", ImVec2(rest.x, rest.y * 0.52f));
        DrawMemGraph(series);
        ImGui::EndChild();
        ImGui::BeginChild("##mem_details", ImVec2(0.0f, 0.0f)); // fills the rest
        DrawDetailsBody(mem, colors);
        ImGui::EndChild();
    }
}

} // namespace om::ui