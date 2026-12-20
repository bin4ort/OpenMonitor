// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/widgets/history_graph.h"

#include "implot.h"

#include <algorithm>
#include <limits>
#include <vector>

#include "ui/widgets/graph_sanitize.h"

namespace om::ui::widgets {

void DrawHistoryGraph(const char* id, std::span<const GraphSeries> series,
                      const GraphConfig& cfg) {
    int max_count = 0;
    for (const GraphSeries& s : series) max_count = std::max(max_count, s.count);
    if (max_count <= 0) return; // nothing to draw yet

    const float height = cfg.height > 0.0f ? cfg.height : ImGui::GetContentRegionAvail().y;
    if (height <= 0.0f) return;

    // Valid-sample range for this graph (issue #9): a fixed range makes
    // [y_min, y_max] the validity window; an auto-scaled graph has no
    // declared upper bound, but the IDataSource convention still marks
    // negative floats as "unavailable" — so negatives are never valid data
    // and can never drag the auto-fit range below zero.
    const float valid_lo = cfg.auto_scale ? 0.0f : cfg.y_min;
    const float valid_hi =
        cfg.auto_scale ? std::numeric_limits<float>::infinity() : cfg.y_max;

    ImPlotFlags flags = ImPlotFlags_NoTitle;
    if (!cfg.show_legend) flags |= ImPlotFlags_NoLegend;
    if (!cfg.interactive) flags |= ImPlotFlags_NoInputs;

    if (!ImPlot::BeginPlot(id, ImVec2(-1.0f, height), flags)) return;

    // Y carries the unit label and (unless auto-scaled) a fixed range —
    // monitor semantics. X is the sample-index domain: keep it undecorated
    // (no ticks/labels/grid); its extent is simply "last N samples".
    ImPlot::SetupAxis(ImAxis_Y1, cfg.y_unit, ImPlotAxisFlags_None);
    ImPlot::SetupAxis(ImAxis_X1, nullptr,
                      ImPlotAxisFlags_NoDecorations | ImPlotAxisFlags_NoGridLines);
    // X = sample-index domain, right-aligned: the newest sample is pinned to
    // the right edge and the visible window is exactly the available history
    // [0, count-1]. Set EVERY frame with ImPlotCond_Always — ImPlot's automatic
    // fit runs only once (on the first plotted frame, when the ring buffer
    // holds just a handful of samples) and would freeze a degenerate domain,
    // after which the trace can never span the window again and series render
    // as disconnected stray segments. Once the ring reaches capacity the window
    // becomes a true fixed-length scrolling view (last N samples).
    const float x_max = static_cast<float>(std::max(1, max_count - 1));
    ImPlot::SetupAxisLimits(ImAxis_X1, 0.0f, x_max, ImPlotCond_Always);
    if (!cfg.auto_scale)
        ImPlot::SetupAxisLimits(ImAxis_Y1, cfg.y_min, cfg.y_max, ImPlotCond_Always);

    // Sanitized sample buffers (issue #9). ImPlot consumes the values
    // synchronously inside PlotLine/PlotShaded (fit + render happen at plot
    // time), so one shared scratch buffer across series is safe; thread_local
    // keeps it off the per-frame allocator.
    thread_local std::vector<float> scratch;

    for (const GraphSeries& s : series) {
        if (s.count <= 0 || s.samples == nullptr) continue;
        const char* label = s.label.empty() ? nullptr : s.label.data();
        ImPlotSpec spec;
        spec.LineColor = s.color;
        spec.LineWeight = s.line_weight;
        spec.FillColor = s.color;
        spec.FillAlpha = 0.35f;
        scratch.resize(static_cast<size_t>(s.count));
        if (s.filled) {
            // Shaded renderer has no NaN support: clamp sentinels/out-of-range
            // samples instead (no fill block below zero, finite extents).
            SanitizeFillSamples(s.samples, s.count, valid_lo, valid_hi, 0.0f,
                                scratch.data());
            ImPlot::PlotShaded(label, scratch.data(), s.count, 0.0, 1.0, 0, spec);
        } else {
            // Lines: sentinels/out-of-range become NaN gaps (SkipNaN drops the
            // touching segments; the leading-run hold-fill keeps the renderer
            // anchor finite).
            SanitizeLineSamples(s.samples, s.count, valid_lo, valid_hi,
                                scratch.data());
            spec.Flags = ImPlotLineFlags_SkipNaN;
            ImPlot::PlotLine(label, scratch.data(), s.count, 1.0, 0, spec);
        }
    }
    ImPlot::EndPlot();
}

} // namespace om::ui::widgets