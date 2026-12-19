// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// PROC tab (SPEC §6): headline visible-process count + a sortable process
// list (NAME / STATE / CPU% / RSS, plus THREADS / UID when the source
// provides them) + an honest visibility-scope footer (SPEC §7.4). Consumes
// IDataSource only — swap in the core-backed source later without touching
// this file.
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

class IDataSource;

void DrawProcTab(IDataSource& data, const ThemeColors& colors);

} // namespace om::ui