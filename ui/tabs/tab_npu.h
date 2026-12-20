// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// NPU tab (foundation, SPEC §6/§7): per-device devfreq rows (current/min/max
// frequency, load, transitions, governor) for kernels that expose an NPU
// devfreq entry. There is no public kernel NPU compute-statistics interface,
// so the honest common state is the empty explanation below — never
// fabricated utilization. Consumes IDataSource only.
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

class IDataSource;

void DrawNpuTab(IDataSource& data, const ThemeColors& colors);

} // namespace om::ui