// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/ui.h"

#include <algorithm>

#include "implot.h"

#include "app/core_data_source.h"
#include "ui/icons/icon_font_data.h"
#include "ui/placeholder_data.h"

namespace om::ui {

void OmUiInit(UiContext& ctx, float ui_scale) {
    ctx.ui_scale = ui_scale;
    ctx.colors = DarkTheme();
    ctx.colors.accent = AccentForIndex(ctx.settings.accent_index);

    ImGuiStyle& style = ImGui::GetStyle();
    ApplyTheme(style, ctx.colors);      // base metrics/colors ...
    style.ScaleAllSizes(ui_scale);      // ... then scale for the device density
    style.FontScaleDpi = ui_scale;      // font render scale (fonts bake per size)

    LoadUiFont(*ImGui::GetIO().Fonts, kBaseFontSize);
    // Icon font — project rule: NO emoji/Unicode symbols as icons; every icon
    // is a custom SVG source (assets/icons/*.svg) compiled into this minimal
    // embedded TTF by scripts/make_icon_font.py (pipeline rationale + regen
    // command in that script's docstring). FontDataOwnedByAtlas=false: the
    // bytes are a static constexpr array that outlives the atlas, so ImGui
    // must not free() them (it keeps the pointer for per-size re-bakes).
    {
        ImFontConfig icon_cfg;
        icon_cfg.SizePixels = kBaseFontSize;
        icon_cfg.FontDataOwnedByAtlas = false;
        ctx.icon_font = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(
            const_cast<unsigned char*>(icons::kIconFontTtf), icons::kIconFontTtfSize,
            kBaseFontSize, &icon_cfg, icons::kIconGlyphRanges);
    }
    ImGui::GetIO().Fonts->Build();

    ImPlot::CreateContext();
    ApplyImPlotTheme(ImPlot::GetStyle(), ctx.colors);

    // Real data source: core-backed sampling (om::Sampler + net/proc
    // collectors) on a dedicated thread; see app/core_data_source.h. The
    // sampler thread starts on the first OmUiFrame Update(); settings
    // changes (refresh interval, loopback visibility) are applied by the
    // app shell via the CoreDataSource setters.
    ctx.data = std::make_unique<om::app::CoreDataSource>(
        om::ProcfsRoot{}, ctx.settings.refresh_interval_ms);
    ctx.simulated = false;
}

void OmUiFrame(UiContext& ctx, float dt) {
    // Apply settings refresh-interval changes to the sampler tick rate
    // (issue #12): the overlay edits settings.refresh_interval_ms, but the
    // sampler only picks that up through the setter (the ctor takes the
    // initial value). Compare-and-apply keeps this cheap and idempotent.
    if (ctx.data && ctx.settings.refresh_interval_ms != ctx.applied_refresh_ms) {
        ctx.data->SetRefreshIntervalMs(ctx.settings.refresh_interval_ms);
        ctx.applied_refresh_ms = ctx.settings.refresh_interval_ms;
    }
    if (ctx.data) ctx.data->Update(dt);

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    // Keep content clear of the system navigation bar (bottom-clipping fix):
    // the window still spans the full viewport (edge-to-edge background), but
    // extra bottom window padding reserves the inset. The NDK (r30) exposes no
    // WindowInsets C API, so the app shell passes a density-scaled 48 dp
    // estimate (app/native_entry.cpp); SPEC's edge-to-edge decision stays open.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(ImGui::GetStyle().WindowPadding.x,
                               ImGui::GetStyle().WindowPadding.y + ctx.bottom_inset_px));
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("OpenMonitor##main", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);
    DrawTabBar(ctx.tabs, ctx);
    ImGui::Separator();
    ImGui::BeginChild("##content", ImGui::GetContentRegionAvail(), ImGuiChildFlags_None);
    DrawTabContent(ctx.tabs, ctx);
    ImGui::EndChild();
    // Pop the main-window style overrides BEFORE the settings overlay so the
    // modal popup does not inherit the nav-bar bottom padding / zero rounding.
    // (LIFO: WindowRounding was pushed last, then WindowPadding.)
    ImGui::PopStyleVar(); // WindowRounding
    ImGui::PopStyleVar(); // WindowPadding
    // The overlay must be drawn while the main window is still current (inside
    // Begin/End): BeginPopupModal seeds the popup ID from the current window's
    // ID stack, and the gear's OpenPopup (tab_shell.cpp) is seeded from the
    // main window. Drawing it after End() would seed it from ImGui's implicit
    // fallback window instead, so the IDs would never match and the popup would
    // silently never open. See tests/test_settings_overlay.cpp.
    DrawSettingsOverlay(&ctx.tabs.settings_open, ctx.settings, ctx.colors);
    ImGui::End();
}

void OmUiShutdown() {
    if (ImPlot::GetCurrentContext() != nullptr) ImPlot::DestroyContext();
}

int OmUiRedrawDelayMs(const UiContext& ctx) {
    return std::clamp(ctx.settings.refresh_interval_ms, 100, 10000);
}

} // namespace om::ui