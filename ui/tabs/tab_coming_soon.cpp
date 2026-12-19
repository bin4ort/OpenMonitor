// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_coming_soon.h"

#include "ui/theme.h"

namespace om::ui {

void DrawComingSoonPanel(const char* metric, ImVec4 accent,
                         std::span<const std::string_view> planned) {
    // Centered title with an accent underline.
    ImGui::PushStyleColor(ImGuiCol_Text, accent);
    ImGui::PushFont(nullptr, kBaseFontSize * 1.8f);
    const float title_w = ImGui::CalcTextSize(metric).x;
    ImGui::SetCursorPosX((ImGui::GetWindowWidth() - title_w) * 0.5f);
    ImGui::TextUnformatted(metric);
    const ImVec2 title_min = ImGui::GetItemRectMin();
    const ImVec2 title_max = ImGui::GetItemRectMax();
    ImGui::PopFont();
    ImGui::PopStyleColor();
    ImGui::GetWindowDrawList()->AddRectFilled(
        ImVec2(title_min.x, title_max.y + 4.0f), ImVec2(title_max.x, title_max.y + 6.0f),
        ImGui::ColorConvertFloat4ToU32(accent));
    ImGui::Dummy(ImVec2(0.0f, 20.0f));

    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::SetCursorPosX((ImGui::GetWindowWidth() -
                          ImGui::CalcTextSize("coming in a later milestone").x) *
                         0.5f);
    ImGui::TextUnformatted("coming in a later milestone");
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0.0f, 12.0f));

    // What lands here (no data yet — SPEC §7.4: no fake data).
    for (const std::string_view line : planned) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
        ImGui::TextWrapped("- %.*s", static_cast<int>(line.size()), line.data()); // wraps at window width (BulletText clipped long lines)
        ImGui::PopStyleColor();
    }
    ImGui::Dummy(ImVec2(0.0f, 8.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextUnformatted("See SPEC.md (roadmap + data sources).");
    ImGui::PopStyleColor();
}

} // namespace om::ui