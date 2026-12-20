// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// HIST tab (issue #15): 7-day system-load history. Hourly CPU/memory
// averages aggregated from the on-device history log (core/history_log.h),
// rendered as two line series (CPU, MEM) over a fixed 0..100% y range, with
// the UTC window range and sample coverage as a caption.
//
// Like the BATT tab, history data is deliberately DECOUPLED from
// IDataSource (the frozen sampler contract): the app shell loads hourly
// buckets from the log file on demand (app/history_logger.cpp,
// LoadHistBuckets) and publishes them via SetActiveHistView(); the tab
// renders what is published and an honest empty state otherwise.
// Unavailable hours (sentinel -1) become graph gaps — never fabricated
// values (SPEC §7, issue #9).
#pragma once

#include <cstdint>
#include <span>

#include "imgui.h"
#include "ui/theme.h"

namespace om::ui {

// One hourly aggregation bucket. Mirrors core::HistoryHourBucket (the app
// shell maps between the two so this layer stays core-include-free).
struct HistBucket {
    std::int64_t hour_start_s = 0; // UTC hour start (unix seconds)
    float cpu_avg_pct = -1.0f;     // -1 = unavailable (sentinel)
    float mem_avg_pct = -1.0f;     // -1 = unavailable (sentinel)
    int sample_count = 0;          // samples aggregated into this bucket
};

// One frame's history view. valid=false (or empty buckets) renders the
// empty state. `buckets` is a non-owning span that must stay alive for the
// frame (the publisher owns the storage).
struct HistView {
    bool valid = false;
    std::span<const HistBucket> buckets;
};

// Renders the HIST tab content for one frame.
void DrawHistTab(const HistView& view, const ThemeColors& colors);

// Publishes the history view for the tab shell (called by the app shell
// when buckets are (re)loaded; pass nullptr to clear). The pointee must
// remain valid until the next SetActiveHistView() call.
void SetActiveHistView(const HistView* view) noexcept;

// The published view, or nullptr when none is published (the tab shell
// then renders the empty state).
[[nodiscard]] const HistView* ActiveHistView() noexcept;

} // namespace om::ui
