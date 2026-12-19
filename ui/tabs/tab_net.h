// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// NET tab (SPEC §6): headline aggregate RX rate + RX/TX history graph +
// per-interface rows (rates, totals, cumulative errors/drops). Consumes
// IDataSource only — swap in the core-backed source later without touching
// this file.
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

class IDataSource;

void DrawNetTab(IDataSource& data, const ThemeColors& colors);

} // namespace om::ui