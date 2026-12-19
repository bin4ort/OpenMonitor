// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Settings overlay (gear): refresh interval, loopback visibility, accent
// color (SPEC §6). v1 is in-memory only — nothing persists (SPEC §4.1/§6).
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

struct UiSettings {
    int refresh_interval_ms = 1000; // selectable 0.5/1/2/5 s (SPEC §5)
    bool show_loopback = false;     // NET tab (later milestone); stored now
    int accent_index = 0;           // index into AccentPresets()
};

struct AccentPreset {
    const char* name;
    ImVec4 color;
};

const AccentPreset* AccentPresets();
int AccentPresetCount();
ImVec4 AccentForIndex(int index);

// Modal overlay; call every frame. *p_open drives visibility (gear button /
// close button). Accent changes re-apply the theme immediately.
void DrawSettingsOverlay(bool* p_open, UiSettings& settings, ThemeColors& colors);

} // namespace om::ui