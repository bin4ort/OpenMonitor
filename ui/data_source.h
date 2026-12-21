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
//  - The NET contract below (NetIfaceView / NetSample / GetNet / NetRx-
//    History / NetTxHistory) and the threads/uid fields of ProcessSample are
//    FROZEN: sibling UI workstreams code against exactly these shapes.
//    Extend additively only — never alter signatures or field names.
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace om::ui {

// Per-cluster frequency summary (additive 2026-12-20, SPEC §6 frequency
// meter): one row per cpufreq policy = one hardware cluster (cores that
// always share a frequency). Sentinel convention as everywhere: <0 floats /
// empty string_views / empty spans = unavailable; never fabricated (SPEC §7).
struct CpuClusterFreq {
    std::string_view policy;          // e.g. "policy0"; empty = unknown
    std::span<const int> cpus;        // member core ids (sorted); empty = unknown
    float cur_mhz = -1.0f;            // <0 = unavailable
    float scaling_min_mhz = -1.0f;    // <0 = unavailable (configured floor)
    float scaling_max_mhz = -1.0f;    // <0 = unavailable (configured ceiling)
    float cpuinfo_min_mhz = -1.0f;    // <0 = unavailable (hardware floor)
    float cpuinfo_max_mhz = -1.0f;    // <0 = unavailable (hardware ceiling)
    std::string_view governor;        // empty = unavailable
};

struct CpuSample {
    float total_percent = 0.0f;              // 0..100 across all cores
    std::span<const float> per_core_percent; // CoreCount() entries, current
    float load_1 = 0.0f;
    float load_5 = 0.0f;
    float load_15 = 0.0f;
    float max_freq_mhz = -1.0f;              // <0 = unavailable
    float max_temp_c = -1.0f;                // <0 = unavailable
    std::string_view governor;               // empty = unavailable
    // --- frequency detail (additive 2026-12-20, SPEC §6 frequency meter) ---
    std::span<const float> per_core_freq_mhz; // CoreCount() entries aligned
                                              // to per_core_percent; <0 =
                                              // unavailable per core
    std::span<const CpuClusterFreq> clusters; // cluster summary rows (empty =
                                              // no cpufreq data available)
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
    std::uint64_t threads = 0;   // 0 = unknown (additive; kept source-compatible)
    int uid = -1;                // <0 = unavailable (additive)
};

// ---------------------------------------------------------------------------
// FROZEN NET contract (data-core workstream, 2026-12-19). The sibling UI
// child codes its NET tab against exactly these shapes; additive extension
// only.
// ---------------------------------------------------------------------------
struct NetIfaceView {
    std::string_view name;
    float rx_bps = -1.0f;             // <0 = unavailable
    float tx_bps = -1.0f;             // <0 = unavailable
    std::uint64_t rx_bytes_total = 0;
    std::uint64_t tx_bytes_total = 0;
    std::uint64_t rx_errors = 0;      // cumulative since boot
    std::uint64_t rx_drops = 0;
    std::uint64_t tx_errors = 0;
    std::uint64_t tx_drops = 0;
};
struct NetSample {
    std::span<const NetIfaceView> interfaces;  // stable order; lo excluded by default
    int tcp_established = -1;                  // <0 = unavailable
};

// ---------------------------------------------------------------------------
// GPU/NPU foundation contract (feat/gpu-npu-base, ADDITIVE — not frozen yet;
// sibling workstreams may evolve these, extend additively). Views follow the
// same conventions as above: unavailable = negative float / empty string_view
// (SPEC §7), string_views point into producer-owned storage. The producer is
// CoreDataSource (app/core_data_source), backed by the probe-driven collectors
// in core/gpu_npu.h: devfreq class entries + optional Adreno kgsl / Mali
// platform vendor probes. Devices are classified by a documented name-token
// heuristic (core/gpu_npu.h); "other"-classified devices are never shown as
// GPU/NPU.
// ---------------------------------------------------------------------------
struct DevfreqDeviceView {
    std::string_view name;          // devfreq device directory name
    std::string_view kind;          // classification: "gpu"/"npu"/"ddr"/"cpu"/"other"
    float cur_freq_mhz = -1.0f;     // <0 = unavailable
    float min_freq_mhz = -1.0f;     // <0 = unavailable
    float max_freq_mhz = -1.0f;     // <0 = unavailable
    float load_percent = -1.0f;     // <0 = unavailable (kernel cur_load, 0..100)
    std::uint64_t transition_count = 0;
    bool has_transition_count = false; // false = trans_stat node missing
    std::string_view governor;      // empty = unavailable
};

struct GpuProcMemView {
    std::uint64_t pid = 0;
    std::uint64_t mem_bytes = 0;    // GPU memory currently allocated by the process
};

struct GpuSample {
    std::span<const DevfreqDeviceView> devices; // devfreq entries classified as GPU
    float busy_percent = -1.0f;   // vendor GPU busy % (Adreno kgsl); <0 = unavailable
    float kgsl_freq_mhz = -1.0f;  // Adreno kgsl gpu_frequency fallback; <0 = unavailable
    std::span<const GpuProcMemView> proc_mem;   // per-process GPU memory; empty = not exposed
};

struct NpuSample {
    std::span<const DevfreqDeviceView> devices; // devfreq entries classified as NPU
};

class IDataSource {
public:
    virtual ~IDataSource() = default;

    virtual int CoreCount() const = 0;

    // Advance data generation by dt seconds (placeholder) / pump the sampler
    // (real adapter). Called once per rendered frame from OmUiFrame.
    virtual void Update(float dt_seconds) = 0;

    // Runtime refresh-interval change (settings overlay -> sampler tick
    // rate, issue #12). Default no-op: placeholder/test sources stay
    // source-compatible; the real CoreDataSource overrides it.
    virtual void SetRefreshIntervalMs(int) {}

    virtual CpuSample GetCpu() = 0;
    virtual MemSample GetMem() = 0;
    virtual std::span<const ProcessSample> TopProcesses() = 0;

    // NET tab (frozen contract — see comment above).
    virtual NetSample GetNet() = 0;

    // GPU/NPU tabs (feat/gpu-npu-base, ADDITIVE). Default implementations
    // return the honest empty state so existing IDataSource implementations
    // (placeholder source, test fakes) stay source-compatible; the real
    // CoreDataSource overrides them.
    virtual GpuSample GetGpu() { return {}; }
    virtual NpuSample GetNpu() { return {}; }

    // History views (contiguous, oldest->newest).
    virtual std::span<const float> CpuTotalHistory() = 0;
    virtual std::span<const float> CpuCoreHistory(int core) = 0;
    virtual std::span<const float> MemUsedHistory() = 0;
    virtual std::span<const float> MemSwapHistory() = 0;
    virtual std::span<const float> NetRxHistory() = 0;  // aggregate rx B/s
    virtual std::span<const float> NetTxHistory() = 0;  // aggregate tx B/s
};

} // namespace om::ui
