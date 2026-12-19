// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Minimal data interface consumed by the UI layer.
//
// INTEGRATION POINT (core workstream): the real collectors live in core/
// (om::Sampler, immutable snapshots, ring buffers — SPEC §5/§7). The UI
// foundation deliberately does NOT include core/ headers: the core API is
// owned by a parallel workstream, so the UI codes against this stub. A later
// phase adds a core-backed IDataSource (sampling om::Sampler, linearizing
// ring history into contiguous views) and swaps it in OmUiInit — tabs and
// widgets need no changes.
//
// Conventions:
//  - Percentages are 0..100 floats.
//  - "Unavailable" values are negative floats / empty string_views; the UI
//    renders those as "-" (SPEC §4.4/§7: missing data degrades, never crashes).
//  - History views are contiguous oldest->newest buffers (SPEC §5: 300-sample
//    ring buffers; a core adapter must linearize wrapped rings here).
#pragma once

#include <span>
#include <string_view>

namespace om::ui {

struct CpuSample {
    float total_percent = 0.0f;              // 0..100 across all cores
    std::span<const float> per_core_percent; // CoreCount() entries, current
    float load_1 = 0.0f;
    float load_5 = 0.0f;
    float load_15 = 0.0f;
    float max_freq_mhz = -1.0f;              // <0 = unavailable
    float max_temp_c = -1.0f;                // <0 = unavailable
    std::string_view governor;               // empty = unavailable
};

struct MemSample {
    float total_mib = 0.0f;
    float used_mib = 0.0f;       // SPEC §7: used = MemTotal - MemAvailable
    float available_mib = 0.0f;
    float swap_total_mib = 0.0f;
    float swap_used_mib = 0.0f;
    bool zram_active = false;    // SPEC §7: zram appears as swap on Android
};

struct ProcessSample {
    int pid = 0;
    std::string_view name;
    std::string_view state;      // single letter: R/S/D/Z/...
    float cpu_percent = 0.0f;
    float rss_mib = 0.0f;
};

class IDataSource {
public:
    virtual ~IDataSource() = default;

    virtual int CoreCount() const = 0;

    // Advance data generation by dt seconds (placeholder) / pump the sampler
    // (real adapter). Called once per rendered frame from OmUiFrame.
    virtual void Update(float dt_seconds) = 0;

    virtual CpuSample GetCpu() = 0;
    virtual MemSample GetMem() = 0;
    virtual std::span<const ProcessSample> TopProcesses() = 0;

    // History views (contiguous, oldest->newest).
    virtual std::span<const float> CpuTotalHistory() = 0;
    virtual std::span<const float> CpuCoreHistory(int core) = 0;
    virtual std::span<const float> MemUsedHistory() = 0;
    virtual std::span<const float> MemSwapHistory() = 0;
};

} // namespace om::ui