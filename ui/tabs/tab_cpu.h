// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CPU tab (SPEC §6 + user layout update 2026-12-20): headline total + dim
// meta + one smaller, longer total-load window + a responsive grid of small
// per-core history graphs + detail rows (governor / max freq / temp).
// Consumes IDataSource only — swap in the core-backed source later without
// touching this file.
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

class IDataSource;

void DrawCpuTab(IDataSource& data, const ThemeColors& colors);

} // namespace om::ui