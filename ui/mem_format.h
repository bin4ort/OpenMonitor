// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Byte-formatting utility for memory display (MEM rework, 2026-12-23).
//
// MemSample values are MiB-based (ui/data_source.h); this converts them to
// the user's chosen display unit: GiB (2^30 bytes, DEFAULT) or GB (10^9
// bytes), per the settings-overlay toggle. Values below one unit stay in
// MiB -- readable for small figures like zram stats, and keeps the MEM
// tab's existing strings. Sentinel handling per SPEC §7: negative or
// non-finite input yields "-", never a fabricated number.
//
// The utility is display-layer only and carries no ImGui dependency, so
// other byte-displaying tabs (NET totals, PROC RSS, ...) can reuse it
// together with the ActiveUnit() bridge below.
#pragma once

#include <string>

namespace om::ui::memfmt {

enum class Unit {
    Gib = 0, // binary: 1 GiB = 2^30 bytes = 1024 MiB (DEFAULT)
    Gb = 1,  // decimal: 1 GB = 10^9 bytes
};

constexpr Unit kDefaultUnit = Unit::Gib;

// A MiB value at or above the threshold scales to the unit; below it the
// value stays in MiB. kMibPerGb = 10^9 bytes expressed in MiB.
constexpr float kMibPerGib = 1024.0f;
constexpr float kMibPerGb = 1000000000.0f / (1024.0f * 1024.0f);

// Display label for the unit ("GiB" / "GB").
const char* UnitLabel(Unit unit);

// "7.55 GiB" / "5.03 GB" / "700 MiB"; sentinel (negative/non-finite) -> "-".
std::string FormatMib(float mib, Unit unit);

// "62%" rounded (not truncated, so a headline and its detail rows always
// agree); sentinel (negative/non-finite) -> "-".
std::string FormatPercent(float percent);

// Process-wide active unit. The settings overlay (ui/settings_overlay.cpp)
// writes it when the user toggles GB/GiB; display tabs read it. Bridge
// because DrawMemTab() receives only IDataSource + ThemeColors and its call
// site (ui/tabs/tab_shell.cpp) is owned by another worker. UI-thread only,
// like the rest of the UI layer -- not synchronized.
Unit ActiveUnit();
void SetActiveUnit(Unit unit);

} // namespace om::ui::memfmt