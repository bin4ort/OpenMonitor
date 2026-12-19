// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/ui.h"

#include <algorithm>

#include "implot.h"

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
    ImGui::GetIO().Fonts->Build();

    ImPlot::CreateContext();
    ApplyImPlotTheme(ImPlot::GetStyle(), ctx.colors);

    // PLACEHOLDER data source. INTEGRATION POINT: replace with a core-backed
    // IDataSource (om::Sampler + linearized ring history) when the core
    // workstream's API stabilizes; set ctx.simulated = false then.
    ctx.data = std::make_unique<PlaceholderDataSource>();
    ctx.simulated = true;
}

void OmUiFrame(UiContext& ctx, float dt) {
    if (ctx.data) ctx.data->Update(dt);

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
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
    ImGui::End();
    ImGui::PopStyleVar();

    DrawSettingsOverlay(&ctx.tabs.settings_open, ctx.settings, ctx.colors);
}

void OmUiShutdown() {
    if (ImPlot::GetCurrentContext() != nullptr) ImPlot::DestroyContext();
}

int OmUiRedrawDelayMs(const UiContext& ctx) {
    return std::clamp(ctx.settings.refresh_interval_ms, 100, 10000);
}

} // namespace om::ui