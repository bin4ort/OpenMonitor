// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// GPU tab (foundation, SPEC §6/§7): headline GPU busy percentage (Adreno kgsl
// where exposed) + per-device devfreq rows (current/min/max frequency, load,
// transitions, governor) + per-process GPU memory when kgsl exposes it.
// Probe-driven and honest: a kernel that exposes nothing renders an explicit
// empty state, never fabricated numbers. Consumes IDataSource only.
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

class IDataSource;

void DrawGpuTab(IDataSource& data, const ThemeColors& colors);

} // namespace om::ui