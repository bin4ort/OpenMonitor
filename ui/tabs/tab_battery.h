// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// BATT tab (issue #16): battery level headline + charging-state text +
// detail rows (status, health, current/voltage/power estimate, time
// estimate, temperature, AC/USB state, technology). v1 is stats-only — no
// graph (a level-history graph is flagged as future work in the report).
//
// The tab consumes om::BatterySource (core/battery.h), deliberately
// DECOUPLED from IDataSource: battery data does not flow through the
// sampler in v1. The app shell registers the process-lifetime source via
// SetBatterySource() (app/battery_source.cpp); DrawTabContent reads it
// through ActiveBatterySource(). Every unavailable field renders as "-"
// (SPEC §7) — the tab never crashes and never fabricates.
#pragma once

#include <memory>

#include "core/battery.h"
#include "ui/theme.h"

namespace om::ui {

// Renders the BATT tab content for one frame: one Read() per frame.
void DrawBatteryTab(const om::BatterySource& source, const ThemeColors& colors);

// Registers the process-lifetime battery source (called once by the app
// shell at library load; idempotent). Pass nullptr to unregister.
void SetBatterySource(std::shared_ptr<om::BatterySource> source);

// The registered source, or nullptr when none is registered (the tab shell
// then renders an "unavailable" placeholder).
[[nodiscard]] const om::BatterySource* ActiveBatterySource();

} // namespace om::ui