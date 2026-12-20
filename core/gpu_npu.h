// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// GPU/NPU foundation collectors (feat/gpu-npu-base, SPEC §7). Probe-driven:
// the scan reports what the device actually exposes and nothing else — every
// node is optional, missing/unreadable/garbage degrades to nullopt/empty and
// is NEVER fabricated.
//
// Scanned interfaces (all best-effort, none required):
//
//   * /sys/class/devfreq/<device>/ — the generic kernel devfreq interface.
//     The same node family (cur_freq, min_freq, max_freq, available_frequencies,
//     cur_load, trans_stat, governor) serves GPU, NPU, DDR and CPU frequency
//     scaling; the device NAME is the only hint of what it drives, so the
//     class is a documented best-effort token heuristic (see
//     classify_devfreq_name below). Unit caveat: the devfreq ABI does not fix
//     a frequency unit — some drivers report Hz, others kHz (see
//     devfreq_raw_to_mhz). Raw values are kept as read; conversion is
//     best-effort and validated per device with scripts/probe_gpu_npu.sh.
//
//   * /sys/class/kgsl/kgsl/ — Qualcomm Adreno GPU driver. gpu_busy_percentage
//     gives GPU utilization; proc/<pid>/mem gives per-process GPU memory
//     (bytes). Both are driver-internal and not guaranteed on every kernel;
//     proc entries of other UIDs may be EPERM for an unprivileged app (SPEC
//     §7: degrade, never crash).
//
//   * /sys/devices/platform/*mali* and the common ARM nesting
//     /sys/devices/platform/soc/*mali* — Mali GPU platform devices, scanned
//     as a fallback when the devfreq class does not expose the GPU (their
//     devfreq child, when present, yields the same node family).
//
// There is NO public kernel interface for NPU compute statistics (vendor SDKs
// are closed-source); an NPU that exposes no devfreq entry simply produces an
// empty NPU scan — the honest answer, and the deliverable of this foundation.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/om_core.hpp" // om::ProcfsRoot

namespace om {

// What a devfreq device most likely drives. The kernel does not say; this is
// a name-token heuristic (see classify_devfreq_name).
enum class DevfreqClass {
    Gpu,
    Npu,
    Ddr,
    Cpu,
    Other,
};

// Stable lowercase label for a class ("gpu", "npu", "ddr", "cpu", "other"),
// used by the mapping layer and the tabs.
[[nodiscard]] std::string_view devfreq_class_name(DevfreqClass klass) noexcept;

// Best-effort classification of a devfreq device name. The name is the only
// hint the kernel gives; matching is ASCII case-insensitive substring on the
// documented token lists, checked in the order gpu -> npu -> ddr -> cpu so a
// name containing several tokens resolves deterministically. Anything else
// (including the empty name) is Other — shown honestly, never guessed as a
// GPU/NPU.
//   gpu: "gpu", "adreno", "kgsl", "mali", "pvr"
//   npu: "npu", "tpu"
//   ddr: "ddr", "dmc", "mem"
//   cpu: "cpu"
[[nodiscard]] DevfreqClass classify_devfreq_name(std::string_view name) noexcept;

// Convert a raw sysfs frequency value to MHz. The devfreq/kgsl ABI does not
// fix a unit: some drivers report Hz, others kHz. Heuristic (documented, and
// validated per device by scripts/probe_gpu_npu.sh): a raw value >= 5,000,000
// is treated as Hz, a smaller one as kHz — real SoC frequencies are far above
// 5 Hz and far below 5 MHz-in-Hz, so the split is safe in practice. Results
// outside (0, 10000] MHz are rejected as implausible. nullopt = implausible.
[[nodiscard]] std::optional<float> devfreq_raw_to_mhz(std::uint64_t raw) noexcept;

// One /sys/class/devfreq/<device> entry (or a Mali platform devfreq child).
struct DevfreqEntry {
    std::string name; // devfreq device directory name (Mali fallback: "<platform>:<child>")
    DevfreqClass klass = DevfreqClass::Other;
    std::optional<std::uint64_t> cur_freq_raw; // node missing/unreadable/garbage
    std::optional<std::uint64_t> min_freq_raw;
    std::optional<std::uint64_t> max_freq_raw;
    std::vector<std::uint64_t> available_freqs_raw; // empty = missing/garbage;
                                                    // individually unparseable
                                                    // tokens are skipped
    std::optional<double> load_percent;  // cur_load, sanity-checked to 0..100
    std::optional<std::uint64_t> transition_count; // trans_stat first line (nullopt = node missing)
    std::string governor; // empty = missing/unreadable
};

// Per-process GPU memory from the Adreno kgsl driver (bytes).
struct GpuProcMem {
    std::uint64_t pid = 0;
    std::uint64_t mem_bytes = 0;
};

// Vendor-specific GPU probes (Adreno kgsl / Mali platform). All optional.
struct GpuVendorInfo {
    bool kgsl_present = false;            // /sys/class/kgsl/kgsl exists
    std::optional<double> busy_percent;   // gpu_busy_percentage (0..100 sanity-checked)
    std::optional<std::uint64_t> gpu_freq_raw; // gpu_frequency (same unit caveat as devfreq)
    bool mali_present = false;            // a *mali* platform device was found
    std::vector<GpuProcMem> proc_mem;     // kgsl proc/<pid>/mem, sorted by mem_bytes desc
};

// Result of one probe-driven scan. devfreq_present is false when
// /sys/class/devfreq itself is missing/unreadable (common on emulators and
// locked-down kernels — the honest empty state).
struct GpuNpuScan {
    bool devfreq_present = false;
    std::vector<DevfreqEntry> entries; // devfreq class entries, directory order
    GpuVendorInfo vendor;
};

// Run the full probe-driven scan. Cheap enough to run per sampling tick:
// a handful of sysfs directories and small virtual files, no procfs walk.
[[nodiscard]] GpuNpuScan read_gpu_npu(const ProcfsRoot& root) noexcept;

} // namespace om
