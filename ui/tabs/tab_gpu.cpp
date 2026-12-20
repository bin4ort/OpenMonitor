// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_gpu.h"

#include <cmath>
#include <cinttypes>
#include <cstdio>
#include <string>
#include <string_view>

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

// Byte formatting for per-process GPU memory: B -> KiB -> MiB -> GiB.
std::string FormatMemBytes(std::uint64_t bytes) {
    constexpr double kKiB = 1024.0;
    constexpr double kMiB = kKiB * 1024.0;
    constexpr double kGiB = kMiB * 1024.0;
    const double b = static_cast<double>(bytes);
    char buf[32];
    if (b < kKiB) {
        std::snprintf(buf, sizeof(buf), "%" PRIu64 " B", bytes);
    } else if (b < kMiB) {
        std::snprintf(buf, sizeof(buf), "%.1f KiB", b / kKiB);
    } else if (b < kGiB) {
        std::snprintf(buf, sizeof(buf), "%.1f MiB", b / kMiB);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f GiB", b / kGiB);
    }
    return std::string(buf);
}

// One devfreq device: the (possibly long) device name on its own line, then
// the frequency row, then a dim detail row that only appears when at least
// one extra fact (load / governor / transitions) is actually exposed.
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

void DrawGpuTab(IDataSource& data, const ThemeColors& colors) {
    const GpuSample gpu = data.GetGpu();
    const bool has_busy = gpu.busy_percent >= 0.0f;
    const bool has_kgsl_freq = gpu.kgsl_freq_mhz >= 0.0f;
    const bool has_devices = !gpu.devices.empty();
    const bool has_proc_mem = !gpu.proc_mem.empty();
    const bool anything = has_busy || has_kgsl_freq || has_devices || has_proc_mem;

    if (!anything) {
        // Honest empty state (SPEC §7): the kernel exposes no GPU data to
        // unprivileged apps. Explain plainly instead of showing zeros.
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::TextUnformatted("no GPU data exposed by this kernel");
        ImGui::TextUnformatted("no devfreq GPU device and no Adreno kgsl node");
        ImGui::TextUnformatted("readable by unprivileged apps");
        ImGui::PopStyleColor();
        return;
    }

    // Headline (SPEC §6 top band): GPU busy % where the vendor node exposes
    // it; "-" when it does not (never fabricated).
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_bright);
    ImGui::PushFont(nullptr, kBaseFontSize * 2.2f);
    const std::string busy_str = FormatPercent(gpu.busy_percent);
    ImGui::TextUnformatted(busy_str.data(), busy_str.data() + busy_str.size());
    ImGui::PopFont();
    ImGui::PopStyleColor();

    // Meta line: what the kernel actually exposes, nothing more.
    {
        std::string meta;
        if (has_devices) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%zu devfreq device%s",
                          gpu.devices.size(), gpu.devices.size() == 1 ? "" : "s");
            meta += buf;
        } else if (has_busy || has_kgsl_freq) {
            meta = "no devfreq device visible";
        }
        if (has_kgsl_freq) {
            if (!meta.empty()) meta += " \xc2\xb7 ";
            meta += "kgsl freq ";
            meta += FormatMhz(gpu.kgsl_freq_mhz);
        }
        if (!meta.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
            ImGui::TextUnformatted(meta.data(), meta.data() + meta.size());
            ImGui::PopStyleColor();
        }
    }

    // Per-device rows (devfreq entries classified as GPU by the documented
    // name-token heuristic — core/gpu_npu.h).
    for (const DevfreqDeviceView& dev : gpu.devices) {
        DrawDevfreqRow(dev, colors);
    }

    // Per-process GPU memory: only Adreno kgsl exposes it (proc/<pid>/mem);
    // absent for everyone else, which is the honest state.
    if (has_proc_mem) {
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::Separator();
        ImGui::TextUnformatted("process GPU memory (kgsl)");
        for (const GpuProcMemView& pm : gpu.proc_mem) {
            ImGui::Text("pid %" PRIu64 " \xc2\xb7 %s", pm.pid,
                        FormatMemBytes(pm.mem_bytes).c_str());
        }
        ImGui::PopStyleColor();
    }
}

} // namespace om::ui