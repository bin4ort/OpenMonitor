// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_hist.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <ctime> // std::tm, std::strftime
#include <string>
#include <time.h> // ::gmtime_r (POSIX; not guaranteed via <ctime>)
#include <vector>

#include "imgui.h"
#include "ui/widgets/history_graph.h"

namespace om::ui {

namespace {

// One hour, in seconds (mirrors core's kHistoryHourS — kept local so this
// layer stays free of core/ includes; the app shell maps the two).
constexpr std::int64_t kHourS = 3600;

// Process-lifetime registry (atomic pointer: the app/shell thread publishes,
// the render thread reads; the pointee is owned by the publisher and must
// outlive the registration — same contract as SetBatterySource, minus the
// shared_ptr because the view is a per-load snapshot, not a live source).
std::atomic<const HistView*> g_active_hist_view{nullptr};

// Centered dim text (empty-state messages): a zero-height Dummy advances the
// cursor by half the leftover width, then SameLine() pins the text to that
// offset — ItemSize() resets the cursor x to the line start on its own, so
// without SameLine() the text would render left-aligned (caught on-device).
void DrawCenteredDimText(const char* text, const ThemeColors& colors) {
    const ImVec2 text_size = ImGui::CalcTextSize(text);
    const float avail_x = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(std::max(0.0f, (avail_x - text_size.x) * 0.5f), 0.0f));
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

// UTC "MM-DD HH:MM" for an hour timestamp; "-" when gmtime fails (never
// happens for sane timestamps, but degrade rather than crash — SPEC §7).
std::string FormatUtcHour(std::int64_t ts_s) {
    const std::time_t t = static_cast<std::time_t>(ts_s);
    std::tm tm_buf{};
    if (::gmtime_r(&t, &tm_buf) == nullptr) return "-";
    char buf[32]; // "%m-%d %H:%M" is 11 chars + NUL worst case
    std::strftime(buf, sizeof(buf), "%m-%d %H:%M", &tm_buf);
    return std::string(buf);
}

// Empty state: no published view yet (or no buckets) — an honest message,
// never a fabricated graph (SPEC §7).
void DrawEmptyState(const ThemeColors& colors) {
    const float avail_y = ImGui::GetContentRegionAvail().y;
    ImGui::Dummy(ImVec2(0.0f, std::max(0.0f, avail_y * 0.35f)));
    DrawCenteredDimText("no history yet", colors);
    DrawCenteredDimText("hourly samples accumulate while the app runs", colors);
}

} // namespace

void SetActiveHistView(const HistView* view) noexcept {
    g_active_hist_view.store(view, std::memory_order_relaxed);
}

const HistView* ActiveHistView() noexcept {
    return g_active_hist_view.load(std::memory_order_relaxed);
}

void DrawHistTab(const HistView& view, const ThemeColors& colors) {
    if (!view.valid || view.buckets.empty()) {
        DrawEmptyState(colors);
        return;
    }
    const std::span<const HistBucket> buckets = view.buckets;

    // Title band (CPU-tab convention): bright title + dim sub-line.
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_bright);
    ImGui::PushFont(nullptr, kBaseFontSize * 1.4f);
    ImGui::TextUnformatted("7-DAY LOAD HISTORY");
    ImGui::PopFont();
    ImGui::PopStyleColor();

    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted("hourly CPU / memory averages, last 7 days");
    ImGui::PopStyleColor();

    // Sample-index series (the widget's x domain is "bucket index"):
    // sentinel hours (-1) become NaN gaps inside DrawHistoryGraph (issue #9
    // guard), so unavailable hours never render as fabricated data.
    std::vector<float> cpu_pts(buckets.size());
    std::vector<float> mem_pts(buckets.size());
    std::int64_t total_samples = 0;
    std::size_t hours_with_data = 0;
    for (std::size_t i = 0; i < buckets.size(); ++i) {
        cpu_pts[i] = buckets[i].cpu_avg_pct;
        mem_pts[i] = buckets[i].mem_avg_pct;
        total_samples += buckets[i].sample_count;
        if (buckets[i].sample_count > 0) ++hours_with_data;
    }

    std::vector<widgets::GraphSeries> series;
    series.push_back(widgets::GraphSeries{
        .label = "CPU",
        .samples = cpu_pts.data(),
        .count = static_cast<int>(cpu_pts.size()),
        .color = colors.cpu,
        .filled = false,
        .line_weight = 1.5f});
    series.push_back(widgets::GraphSeries{
        .label = "MEM",
        .samples = mem_pts.data(),
        .count = static_cast<int>(mem_pts.size()),
        .color = colors.mem,
        .filled = false,
        .line_weight = 1.5f});

    // Layout: title + sub-line above, one caption line below, the graph
    // fills the rest. Fixed 0..100% y range — load percentages are bounded
    // by definition (and the range is the sentinel validity window).
    const ImVec2 rest = ImGui::GetContentRegionAvail();
    const float spacing_y = ImGui::GetStyle().ItemSpacing.y;
    const float caption_h = ImGui::GetFontSize() + spacing_y;
    const float graph_h = std::max(70.0f, rest.y - caption_h - 2.0f * spacing_y);

    ImGui::BeginChild("##hist_graph", ImVec2(-1.0f, graph_h));
    widgets::DrawHistoryGraph("##hist_graph_plot", series,
                              {.y_unit = "%", .show_legend = true});
    ImGui::EndChild();

    // Caption: UTC window range + sample coverage. The "·" is \xc2\xb7 per
    // the punctuation rule (no emoji/Unicode icons; middot is fine).
    const std::string from = FormatUtcHour(buckets.front().hour_start_s);
    const std::string to = FormatUtcHour(buckets.back().hour_start_s + kHourS);
    char cap_buf[192]; // worst case: 2x 11-char dates + 2x 20-digit counts + text + NUL
    std::snprintf(cap_buf, sizeof(cap_buf),
                  "%s - %s UTC \xc2\xb7 %lld samples \xc2\xb7 %zu/%zu hours with data",
                  from.c_str(), to.c_str(), static_cast<long long>(total_samples),
                  hours_with_data, buckets.size());
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted(cap_buf);
    ImGui::PopStyleColor();
}

} // namespace om::ui
