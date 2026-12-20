// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_npu.h"

#include <cmath>
#include <cinttypes>
#include <cstdio>
#include <string>

#include "ui/data_source.h"

namespace om::ui {

namespace {

// Percentage formatting: negative/NaN = unavailable -> "-" (SPEC §7).
std::string FormatPercent(float percent) {
    if (!(percent >= 0.0f)) return "-";
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%.0f %%", percent);
    return std::string(buf);
}

// Frequency formatting: negative/NaN = unavailable -> "-". Values near whole
// MHz print without a decimal (devfreq clocks usually are), else one digit.
std::string FormatMhz(float mhz) {
    if (!(mhz >= 0.0f)) return "-";
    char buf[24];
    if (std::fabs(mhz - std::round(mhz)) < 0.05) {
        std::snprintf(buf, sizeof(buf), "%.0f MHz", mhz);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f MHz", mhz);
    }
    return std::string(buf);
}

// One devfreq device row — same shape as the GPU tab's rows (duplicated here
// rather than shared: the tabs stay independent foundation units).
void DrawDevfreqRow(const DevfreqDeviceView& dev, const ThemeColors& colors) {
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
    ImGui::TextUnformatted(dev.name.data(),
                           dev.name.data() + dev.name.size());
    ImGui::PopStyleColor();

    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::Text("cur %s \xc2\xb7 min %s \xc2\xb7 max %s",
                FormatMhz(dev.cur_freq_mhz).c_str(),
                FormatMhz(dev.min_freq_mhz).c_str(),
                FormatMhz(dev.max_freq_mhz).c_str());

    // Detail row: only the parts the kernel actually exposes.
    std::string detail;
    if (dev.load_percent >= 0.0f) {
        detail += "load ";
        detail += FormatPercent(dev.load_percent);
    }
    if (!dev.governor.empty()) {
        if (!detail.empty()) detail += " \xc2\xb7 ";
        detail += "gov ";
        detail += std::string(dev.governor);
    }
    if (dev.has_transition_count) {
        if (!detail.empty()) detail += " \xc2\xb7 ";
        char buf[32];
        std::snprintf(buf, sizeof(buf), "transitions %" PRIu64,
                      dev.transition_count);
        detail += buf;
    }
    if (!detail.empty()) {
        ImGui::TextUnformatted(detail.data(),
                               detail.data() + detail.size());
    }
    ImGui::PopStyleColor();
}

} // namespace

void DrawNpuTab(IDataSource& data, const ThemeColors& colors) {
    const NpuSample npu = data.GetNpu();

    if (npu.devices.empty()) {
        // Honest empty state (SPEC §7): no public kernel NPU compute-stats
        // interface exists; explain that plainly instead of showing zeros.
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::TextUnformatted("no NPU data exposed by this kernel");
        ImGui::TextUnformatted("there is no public kernel NPU statistics");
        ImGui::TextUnformatted("interface; an NPU appears here only when it");
        ImGui::TextUnformatted("exposes a devfreq entry");
        ImGui::PopStyleColor();
        return;
    }

    // Meta line: how many NPU devfreq devices were found.
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%zu NPU devfreq device%s",
                      npu.devices.size(), npu.devices.size() == 1 ? "" : "s");
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::TextUnformatted(buf);
        ImGui::PopStyleColor();
    }

    for (const DevfreqDeviceView& dev : npu.devices) {
        DrawDevfreqRow(dev, colors);
    }
}

} // namespace om::ui