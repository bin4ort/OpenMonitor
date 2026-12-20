// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Tab shell: the top bar (CPU | MEM | NET | PROC | BATT | HIST | gear) and
// content dispatch (SPEC §6). Adding a tab: extend Tab + TabLabel/TabAccent,
// add a Draw*Tab function and a case in DrawTabContent (see tabs/).
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

struct UiContext; // defined in ui.h

enum class Tab { Cpu = 0, Mem, Net, Proc, Batt, Hist, COUNT };

const char* TabLabel(Tab tab);
ImVec4 TabAccent(Tab tab, const ThemeColors& colors);

struct TabShellState {
    Tab active = Tab::Cpu;
    bool settings_open = false; // popup-managed visibility of the settings overlay
};

// Top bar: flat tab buttons with an accent underline on the active tab, a
// settings gear at the right edge, and a subtle "SIMULATED DATA" badge while
// placeholder data is active (SPEC §7 honesty).
void DrawTabBar(TabShellState& state, UiContext& ctx);

// Content area of the active tab. Landscape widens graph + list side by side
// (SPEC §6) — handled inside each tab via IsLandscape().
void DrawTabContent(TabShellState& state, UiContext& ctx);

// True when the main viewport is wider than tall.
bool IsLandscape();

} // namespace om::ui
