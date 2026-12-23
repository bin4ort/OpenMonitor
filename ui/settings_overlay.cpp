// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/settings_overlay.h"

#include <algorithm>
#include <iterator>
#include <string>

#include "ui/ui.h" // kAppVersion

namespace om::ui {

namespace {

constexpr int kRefreshOptionsMs[] = {500, 1000, 2000, 5000};
constexpr const char* kRefreshLabels[] = {"0.5 s", "1 s", "2 s", "5 s"};
constexpr int kRefreshOptionCount = 4;

const AccentPreset kAccents[] = {
    {"Cyan", {0.31f, 0.80f, 0.92f, 1.0f}},
    {"Green", {0.47f, 0.86f, 0.55f, 1.0f}},
    {"Amber", {0.96f, 0.76f, 0.33f, 1.0f}},
    {"Violet", {0.72f, 0.58f, 0.96f, 1.0f}},
    {"Coral", {0.96f, 0.52f, 0.45f, 1.0f}},
};

// Small local helper: theme.cpp's Lighten is file-local, and the settings
// overlay needs the same lift for control backgrounds (issue #27).
ImVec4 BgLift(const ImVec4& c, float d) {
    return ImVec4(std::min(1.0f, c.x + d), std::min(1.0f, c.y + d), std::min(1.0f, c.z + d), c.w);
}

} // namespace

const AccentPreset* AccentPresets() { return kAccents; }

int AccentPresetCount() { return static_cast<int>(std::size(kAccents)); }

ImVec4 AccentForIndex(int index) {
    const int n = AccentPresetCount();
    if (n <= 0) return ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    return kAccents[static_cast<size_t>((index % n + n) % n)].color;
}

void SyncActiveMemUnit(const UiSettings& settings) {
    memfmt::SetActiveUnit(settings.mem_unit);
}

void DrawSettingsOverlay(bool* p_open, UiSettings& settings, ThemeColors& colors) {
    // The popup stack is the single source of truth; *p_open is a mirror the
    // gear button reads for its active highlight (tab_shell.cpp). BeginPopupModal
    // is passed nullptr so it never auto-closes on a stale *p_open (the gear
    // only calls OpenPopup and never sets the bool); we mirror the result back.
    const bool open =
        ImGui::BeginPopupModal("om_settings_overlay", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoTitleBar);
    if (p_open != nullptr) *p_open = open;
    if (!open) return;

    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted("Settings - in-memory only in v1 (nothing is persisted)");
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::Spacing();

    // Refresh interval (SPEC §5). Takes effect on the next render-loop cycle.
    int current = 1;
    for (int i = 0; i < kRefreshOptionCount; ++i) {
        if (kRefreshOptionsMs[i] == settings.refresh_interval_ms) current = i;
    }
    ImGui::Text("Refresh interval");
    if (ImGui::BeginCombo("##refresh", kRefreshLabels[current])) {
        for (int i = 0; i < kRefreshOptionCount; ++i) {
            const bool selected = (i == current);
            if (ImGui::Selectable(kRefreshLabels[i], selected)) {
                settings.refresh_interval_ms = kRefreshOptionsMs[i];
                current = i;
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    // Memory display unit (MEM rework, 2026-12-23): GiB (2^30) default vs
    // GB (10^9). The MEM tab reads memfmt::ActiveUnit(); the combo keeps the
    // settings struct and the bridge in sync on every change.
    ImGui::Spacing();
    ImGui::Text("Memory units");
    const char* unit_labels[] = {"GiB (binary)", "GB (decimal)"};
    const int unit_current = (settings.mem_unit == memfmt::Unit::Gb) ? 1 : 0;
    if (ImGui::BeginCombo("##mem_unit", unit_labels[unit_current])) {
        for (int i = 0; i < 2; ++i) {
            const auto u = (i == 0) ? memfmt::Unit::Gib : memfmt::Unit::Gb;
            const bool selected = (i == unit_current);
            if (ImGui::Selectable(unit_labels[i], selected)) {
                settings.mem_unit = u;
                SyncActiveMemUnit(settings);
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    // Loopback visibility — consumed by the NET tab when it lands.
    // The theme sets FrameBg = popup bg with FrameBorderSize 0 (flat look),
    // which renders an unchecked ImGui checkbox completely invisible on the
    // popup (issue #27, confirmed on device): give this control an explicit
    // lifted background + border. CheckMark already comes from the theme
    // (accent color), so a checked box reads clearly.
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_FrameBg, BgLift(colors.panel_bg, 0.14f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, BgLift(colors.panel_bg, 0.20f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, BgLift(colors.panel_bg, 0.24f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox("Show loopback (NET tab, later milestone)", &settings.show_loopback);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);

    // Accent color — re-applies the theme immediately.
    ImGui::Spacing();
    ImGui::Text("Accent color");
    const int accent_count = AccentPresetCount();
    const int accent_current = std::clamp(settings.accent_index, 0, accent_count - 1);
    if (ImGui::BeginCombo("##accent", kAccents[static_cast<size_t>(accent_current)].name)) {
        for (int i = 0; i < accent_count; ++i) {
            const bool selected = (i == accent_current);
            if (ImGui::Selectable(kAccents[static_cast<size_t>(i)].name, selected)) {
                settings.accent_index = i;
                colors.accent = kAccents[static_cast<size_t>(i)].color;
                ApplyTheme(ImGui::GetStyle(), colors); // chrome accents update live
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted(("OpenMonitor " + std::string(kAppVersion) + " - GPL-3.0-only").c_str());
    ImGui::PopStyleColor();

    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

} // namespace om::ui