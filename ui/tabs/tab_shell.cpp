// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_shell.h"

#include "ui/icons/icon_font_data.h"
#include "ui/tabs/tab_battery.h"
#include "ui/tabs/tab_cpu.h"
#include "ui/tabs/tab_hist.h"
#include "ui/tabs/tab_mem.h"
#include "ui/tabs/tab_net.h"
#include "ui/tabs/tab_proc.h"
#include "ui/ui.h"

namespace om::ui {

const char* TabLabel(Tab tab) {
    switch (tab) {
        case Tab::Cpu: return "CPU";
        case Tab::Mem: return "MEM";
        case Tab::Net: return "NET";
        case Tab::Proc: return "PROC";
        case Tab::Batt: return "BATT";
        case Tab::Hist: return "HIST";
        case Tab::COUNT: break;
    }
    return "";
}

ImVec4 TabAccent(Tab tab, const ThemeColors& colors) {
    switch (tab) {
        case Tab::Cpu: return colors.cpu;
        case Tab::Mem: return colors.mem;
        case Tab::Net: return colors.net;
        case Tab::Proc: return colors.proc;
        case Tab::Batt: return colors.batt;
        case Tab::Hist: return colors.accent; // no dedicated token: chrome accent
        case Tab::COUNT: break;
    }
    return colors.accent;
}

bool IsLandscape() {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    return vp->Size.x > vp->Size.y;
}

namespace {

ImU32 ToU32(const ImVec4& c) { return ImGui::ColorConvertFloat4ToU32(c); }

// Icon-font scale for the settings gear (multiplier on kBaseFontSize — the
// same PushFont pattern the headline text uses). Tuned so the glyph's ink
// (~88% of the em) reads at roughly the old freehand gear's visual size.
constexpr float kGearIconScale = 1.7f;

} // namespace

void DrawTabBar(TabShellState& state, UiContext& ctx) {
    const ThemeColors& colors = ctx.colors;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float bar_h = ImGui::GetFrameHeight() * 1.6f;
    const float text_h = ImGui::GetFontSize();
    const float row_y = ImGui::GetCursorScreenPos().y;
    constexpr int kTabN = static_cast<int>(Tab::COUNT);

    // Pass 1 — submit the hit targets and resolve the click BEFORE drawing
    // any visuals. IsItemClicked() on each InvisibleButton is the reliable
    // activation signal (a manual MousePos/MouseClickedPos hit-test did not
    // fire for synthetic taps — hover worked, activation did not). Capturing
    // positions/widths/hover here lets Pass 2 draw from the FINAL
    // state.active, so the frame that receives a tap shows exactly one
    // highlight (issue #24: the old inline draw left tabs submitted before
    // the clicked one using the stale state.active, so the previous tab
    // stayed highlighted for up to a full refresh interval).
    ImVec2 pos[kTabN];
    float tab_w[kTabN];
    bool hovered[kTabN];
    int clicked = -1;
    for (int i = 0; i < kTabN; ++i) {
        const Tab tab = static_cast<Tab>(i);
        ImGui::PushID(i);
        pos[i] = ImGui::GetCursorScreenPos();
        tab_w[i] = ImGui::CalcTextSize(TabLabel(tab)).x + 28.0f;
        ImGui::InvisibleButton("##tab", ImVec2(tab_w[i], bar_h));
        if (ImGui::IsItemClicked()) clicked = i;
        hovered[i] = ImGui::IsItemHovered();
        ImGui::PopID();
        ImGui::SameLine();
    }
    // Ignore tab clicks while the settings modal owns input (belt and
    // braces: the modal already blocks input to items behind it).
    if (clicked >= 0 && !ImGui::IsPopupOpen("om_settings_overlay"))
        state.active = static_cast<Tab>(clicked);

    // Pass 2 — draw the visuals from the final state.active: exactly one
    // tab is highlighted this frame.
    for (int i = 0; i < kTabN; ++i) {
        const Tab tab = static_cast<Tab>(i);
        const bool active = (state.active == tab);
        const ImU32 text_color =
            ToU32(active ? colors.text_bright : (hovered[i] ? colors.text : colors.text_dim));
        dl->AddText(ImVec2(pos[i].x + 14.0f, pos[i].y + (bar_h - text_h) * 0.5f), text_color,
                    TabLabel(tab));
        if (active)
            dl->AddRectFilled(ImVec2(pos[i].x, pos[i].y + bar_h - 2.0f),
                              ImVec2(pos[i].x + tab_w[i], pos[i].y + bar_h),
                              ToU32(TabAccent(tab, colors)));
    }

    // Settings gear pinned to the right edge of the window. Rendered from the
    // embedded icon font (source: assets/icons/gear.svg -> scripts/
    // make_icon_font.py). Project rule: icons are custom SVG sources, never
    // emoji/Unicode symbols — pipeline rationale in that script's docstring.
    const float right_edge =
        ImGui::GetWindowPos().x + ImGui::GetWindowSize().x - ImGui::GetStyle().WindowPadding.x;
    ImGui::SetCursorScreenPos(ImVec2(right_edge - bar_h, row_y));
    ImGui::InvisibleButton("##settings_gear", ImVec2(bar_h, bar_h));
    const bool gear_active =
        ImGui::IsItemActive() || ImGui::IsItemHovered() || state.settings_open;
    if (ctx.icon_font != nullptr) {
        ImGui::PushFont(ctx.icon_font, kBaseFontSize * kGearIconScale);
        const ImVec2 gear_size = ImGui::CalcTextSize(icons::kGearUtf8);
        dl->AddText(ImVec2(right_edge - bar_h * 0.5f - gear_size.x * 0.5f,
                           row_y + bar_h * 0.5f - gear_size.y * 0.5f),
                    ToU32(gear_active ? colors.accent : colors.text_dim),
                    icons::kGearUtf8);
        ImGui::PopFont();
    }
    if (ImGui::IsItemClicked()) ImGui::OpenPopup("om_settings_overlay");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Settings");

    // Simulated-data badge while the placeholder source is active (SPEC §7).
    if (ctx.simulated) {
        static const char kBadge[] = "SIMULATED DATA";
        const float badge_w = ImGui::CalcTextSize(kBadge).x;
        dl->AddText(ImVec2(right_edge - bar_h - badge_w - 16.0f, row_y + (bar_h - text_h) * 0.5f),
                    ToU32(colors.text_dim), kBadge);
    }
}

void DrawTabContent(TabShellState& state, UiContext& ctx) {
    switch (state.active) {
        case Tab::Cpu:
            DrawCpuTab(*ctx.data, ctx.colors);
            break;
        case Tab::Mem:
            DrawMemTab(*ctx.data, ctx.colors);
            break;
        case Tab::Net:
            DrawNetTab(*ctx.data, ctx.colors);
            break;
        case Tab::Proc:
            DrawProcTab(*ctx.data, ctx.colors);
            break;
        case Tab::Batt: {
            // Battery data is deliberately NOT part of IDataSource (issue
            // #16): the app shell registers a BatterySource at load; with
            // none registered there is nothing honest to show.
            if (const om::BatterySource* batt = ActiveBatterySource()) {
                DrawBatteryTab(*batt, ctx.colors);
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ctx.colors.text_dim);
                ImGui::TextUnformatted("battery source unavailable");
                ImGui::PopStyleColor();
            }
            break;
        }
        case Tab::Hist: {
            // History data is deliberately NOT part of IDataSource (issue
            // #15): the app shell loads hourly buckets from the on-device
            // history log and publishes them via SetActiveHistView(); with
            // none published the tab renders its own empty state.
            const HistView* hist = ActiveHistView();
            DrawHistTab(hist != nullptr ? *hist : HistView{}, ctx.colors);
            break;
        }
        case Tab::COUNT:
            break;
    }
}

} // namespace om::ui
