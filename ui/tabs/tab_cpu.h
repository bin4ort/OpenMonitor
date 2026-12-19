// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CPU tab (SPEC §6): headline total + per-core history graph + detail rows.
// Consumes IDataSource only — swap in the core-backed source later without
// touching this file.
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

class IDataSource;

void DrawCpuTab(IDataSource& data, const ThemeColors& colors);

} // namespace om::ui