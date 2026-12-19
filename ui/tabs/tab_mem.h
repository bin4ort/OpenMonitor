// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// MEM tab (SPEC §6): headline used/total + RAM/swap history + detail rows and
// a top-consumers list (sortable). Consumes IDataSource only.
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

class IDataSource;

void DrawMemTab(IDataSource& data, const ThemeColors& colors);

} // namespace om::ui