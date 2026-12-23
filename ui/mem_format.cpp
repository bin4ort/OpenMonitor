// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/mem_format.h"

#include <cmath>
#include <cstdio>

namespace om::ui::memfmt {

namespace {

// Process-wide active unit (see header). Starts at the default (GiB); the
// settings overlay is the only writer.
Unit g_active_unit = kDefaultUnit;

// SPEC §7 sentinel test: negative or non-finite means "unavailable".
bool Valid(float v) { return std::isfinite(v) && v >= 0.0f; }

} // namespace

const char* UnitLabel(const Unit unit) { return unit == Unit::Gb ? "GB" : "GiB"; }

std::string FormatMib(const float mib, const Unit unit) {
    if (!Valid(mib)) return "-"; // SPEC §7: unavailable -> sentinel, never fabricated.

    char buf[32];
    if (unit == Unit::Gb) {
        // MiB (2^20 bytes) -> GB (10^9 bytes) when at or above one GB.
        if (mib >= kMibPerGb) {
            std::snprintf(buf, sizeof(buf), "%.2f GB",
                          static_cast<double>(mib) * 1048576.0 / 1000000000.0);
            return buf;
        }
    } else {
        // MiB -> GiB (2^30 bytes) when at or above one GiB.
        if (mib >= kMibPerGib) {
            std::snprintf(buf, sizeof(buf), "%.2f GiB",
                          static_cast<double>(mib) / 1024.0);
            return buf;
        }
    }
    std::snprintf(buf, sizeof(buf), "%.0f MiB", static_cast<double>(mib));
    return buf;
}

std::string FormatPercent(const float percent) {
    if (!Valid(percent)) return "-";
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%.0f%%", static_cast<double>(percent));
    return buf;
}

Unit ActiveUnit() { return g_active_unit; }

void SetActiveUnit(const Unit unit) { g_active_unit = unit; }

} // namespace om::ui::memfmt