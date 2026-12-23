// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Settings overlay (gear): refresh interval, loopback visibility, accent
// color (SPEC §6). v1 is in-memory only — nothing persists (SPEC §4.1/§6).
#pragma once

#include "imgui.h"

#include "ui/mem_format.h" // memfmt::Unit for the GB/GiB display-unit setting
#include "ui/theme.h"

namespace om::ui {

struct UiSettings {
    int refresh_interval_ms = 1000; // selectable 0.5/1/2/5 s (SPEC §5)
    bool show_loopback = false;     // NET tab (later milestone); stored now
    int accent_index = 0;           // index into AccentPresets()
    memfmt::Unit mem_unit = memfmt::kDefaultUnit; // memory display unit; GiB default
};

struct AccentPreset {
    const char* name;
    ImVec4 color;
};

const AccentPreset* AccentPresets();
int AccentPresetCount();
ImVec4 AccentForIndex(int index);

// Write the settings' memory unit to the process-wide active unit that
// display tabs read (ui/mem_format.h ActiveUnit). The overlay calls this on
// every combo change; exposed so the state transition is testable headlessly
// (combo item rects are not headlessly readable).
void SyncActiveMemUnit(const UiSettings& settings);

// Modal overlay; call every frame while the main window is current (inside
// Begin/End — BeginPopupModal seeds the popup ID from the current window's ID
// stack, which must match the gear's OpenPopup). *p_open is a mirror of the
// popup's open state (the gear reads it for its highlight); the ImGui popup
// stack is the source of truth. Accent changes re-apply the theme immediately.
void DrawSettingsOverlay(bool* p_open, UiSettings& settings, ThemeColors& colors);

} // namespace om::ui