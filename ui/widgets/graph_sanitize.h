// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Sample sanitization shared by the history-graph and core-grid widgets
// (issue #9: sentinel/out-of-range data must never render as garbage).
//
// IDataSource convention (ui/data_source.h): percentages are finite floats
// in 0..100 and rates are >= 0; negative floats and NaN are the "unavailable"
// sentinels. Two remapping modes keep the renderers safe:
//
//  - Line mode (gaps): invalid samples become NaN and the plot is drawn with
//    ImPlotLineFlags_SkipNaN, so segments touching a sentinel are dropped
//    instead of rendered to a bogus coordinate. The LEADING run of invalid
//    samples is hold-filled with the first valid value: ImPlot's line-strip
//    renderer anchors at the first sample, and a NaN anchor would make the
//    first valid segment emit NaN vertices (PrimLine does no NaN checks).
//    An all-invalid series stays all-NaN, which renders nothing.
//
//  - Fill mode (clamped): ImPlot's shaded-area renderer has no NaN support
//    (it writes raw vertices), so invalid samples are clamped instead:
//    non-finite/negative -> baseline (zero-area fill at the origin,
//    invisible), above the fixed range -> range max. Axis extents stay
//    finite and no fill block can appear below zero from -1 entries.
#pragma once

#include <cmath>
#include <limits>

namespace om::ui::widgets {

// True when a sample must not reach the renderer as-is: non-finite, or
// outside the graph's valid range [lo, hi]. Callers with no declared upper
// bound (auto-scaled series) pass hi = +infinity; lo = 0 encodes the
// IDataSource "negative = unavailable" rule for every current series type.
inline bool IsBadSample(float v, float lo, float hi) {
    return !std::isfinite(v) || v < lo || v > hi;
}

// Line mode: dst[i] = valid sample or NaN; leading invalid run hold-filled
// with the first valid value so the renderer anchor is never NaN. An
// all-invalid series stays all-NaN (renders nothing). dst needs >= count
// entries; returns count. src may be null only when count <= 0.
inline int SanitizeLineSamples(const float* src, int count, float lo, float hi,
                               float* dst) {
    if (src == nullptr || count <= 0 || dst == nullptr) return 0;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    int first_valid = -1;
    for (int i = 0; i < count; ++i) {
        if (!IsBadSample(src[i], lo, hi)) {
            first_valid = i;
            break;
        }
    }
    if (first_valid < 0) {
        for (int i = 0; i < count; ++i) dst[i] = nan; // nothing valid: draw nothing
        return count;
    }
    const float lead = src[first_valid];
    for (int i = 0; i < count; ++i) {
        if (i < first_valid) {
            dst[i] = lead; // hold-fill the leading run (anchor safety)
        } else {
            dst[i] = IsBadSample(src[i], lo, hi) ? nan : src[i];
        }
    }
    return count;
}

// Fill mode: dst[i] = clamped sample, never NaN. Non-finite or below lo ->
// baseline; above hi (when hi is finite) -> hi; otherwise pass through.
// dst needs >= count entries; returns count.
inline int SanitizeFillSamples(const float* src, int count, float lo, float hi,
                               float baseline, float* dst) {
    if (src == nullptr || count <= 0 || dst == nullptr) return 0;
    const bool hi_finite = std::isfinite(hi);
    for (int i = 0; i < count; ++i) {
        const float v = src[i];
        if (!std::isfinite(v) || v < lo) {
            dst[i] = baseline; // sentinel/NaN -> flat at the fill origin
        } else if (v > hi && hi_finite) {
            dst[i] = hi; // above a fixed range -> ride the range max
        } else {
            dst[i] = v;
        }
    }
    return count;
}

} // namespace om::ui::widgets