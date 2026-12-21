// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Top-level UI facade: context, init/shutdown, per-frame entry, pacing hint.
// The app shell (app/native_entry.cpp) owns the ImGui context + backends;
// this layer owns theme, fonts, tabs, widgets and the data source.
#pragma once

#include <memory>

#include "imgui.h"

#include "ui/data_source.h"
#include "ui/settings_overlay.h"
#include "ui/tabs/tab_shell.h"
#include "ui/theme.h"

namespace om::ui {

// Version comes from the CMake project version via a compile definition
// (OM_APP_VERSION), so the overlay never drifts from the build (issue #27:
// it was hardcoded at 0.1.0 while the manifest said 0.3.0). The manifest
// versionName is kept in sync at release time (release checklist).
#ifndef OM_APP_VERSION
#define OM_APP_VERSION "0.0.0-unknown"
#endif
constexpr const char* kAppVersion = OM_APP_VERSION;

struct UiContext {
    ThemeColors colors;                // dark palette (accent from settings)
    UiSettings settings;               // in-memory only (SPEC §6)
    int applied_refresh_ms = -1;       // last interval pushed to the sampler (#12)
    TabShellState tabs;                // active tab + overlay state
    std::unique_ptr<IDataSource> data; // placeholder now; core-backed later
    bool simulated = true;             // placeholder data -> "SIMULATED" badge (SPEC §7)
    float ui_scale = 1.0f;             // recorded at init (fonts/metrics baked then)
    ImFont* icon_font = nullptr;       // embedded custom-SVG icon font (set in OmUiInit)
    float bottom_inset_px = 0.0f;      // nav-bar inset; app shell sets from density
};

// Call once after ImGui::CreateContext() + backend init (needs a live ImGui
// context; the ImPlot context is created here). Installs the placeholder data
// source — INTEGRATION POINT: a later phase swaps in a core-backed
// IDataSource (om::Sampler); see data_source.h.
void OmUiInit(UiContext& ctx, float ui_scale);

// Full UI for one frame: tab shell + content + settings overlay. Advances the
// data source by dt.
void OmUiFrame(UiContext& ctx, float dt);

// Destroy the ImPlot context (call before ImGui::DestroyContext()).
void OmUiShutdown();

// Pacing hint for the app shell's render loop: milliseconds until the next
// scheduled redraw (the settings refresh interval). SPEC §5: redraw on tick
// and on input, no busy-wait.
int OmUiRedrawDelayMs(const UiContext& ctx);

} // namespace om::ui