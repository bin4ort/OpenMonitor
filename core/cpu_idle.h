// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Per-core CPU load from cpuidle sysfs (SPEC §6 per-core grid, §7 data
// sources / degradation rules).
//
// Why this exists: the standard per-core source — the cpuN lines of
// /proc/stat — is SELinux-blocked for untrusted_app on Android (fopen
// errno=13, issue #8), and /proc/loadavg is blocked too. The cpuidle tree
// IS readable there and carries the one true per-core load signal left:
// cumulative time spent in each C-state,
//
//   <sys>/devices/system/cpu/cpuN/cpuidle/stateM/residency  (microseconds)
//
// Per-core busy% = (elapsed - idle_delta) / elapsed * 100, where idle_delta
// is the summed residency growth across all of a core's states between two
// ticks. (cpufreq time_in_state is FREQUENCY residency, not load — it is
// deliberately NOT used here; see core/cpufreq.h.)
//
// Honesty contract (SPEC §7): every node is optional. A missing, unreadable,
// non-numeric, or out-of-range value leaves the sentinel (empty residency
// vector -> the delta engine reports that core unavailable) — never an
// error, never a fabricated value. The API-37 test emulator exposes no
// cpuidle tree at all: per-core load degrades to "-" there, honestly.
// Retail devices may differ; probe per device, don't assume.
//
// Injectable root (same ProcfsRoot pattern as core/cpufreq.h) so tests can
// point at fixture sysfs trees. NOTE: this header forward-declares
// om::ProcfsRoot instead of including core/om_core.hpp, because
// om_core.hpp includes this header (the Sampler holds an IdleDeltaEngine
// member) — including it back would be a circular include.
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace om {

struct ProcfsRoot;  // defined in core/om_core.hpp (see header note above)

namespace cpu_idle {

// One core's cumulative cpuidle residency. residency_us[i] is the time the
// core spent in state i (state0..stateN, ordered by state number) since
// boot, in microseconds — the unit the kernel's cpuidle sysfs reports.
// An EMPTY vector is the sentinel: no usable cpuidle data for this core
// (missing cpuidle dir, unreadable/garbage residency node, or a state whose
// residency could not be read — a partial sum would understate idle time
// and overstate load, so the whole core degrades instead).
struct CoreIdle {
  int core_id = -1;  // sysfs core number (cpuN); >= 0 when produced
  std::vector<std::uint64_t> residency_us;  // per state slot; empty = unavailable
};

struct Snapshot {
  // One entry per cpuN directory found (sorted by core_id). A core whose
  // cpuidle tree is absent or unreadable keeps its slot with an EMPTY
  // residency vector, so list position stays aligned with the core id —
  // the same position<->core-id convention /proc/stat provides and the
  // data layer (per-core frequency mapping) relies on.
  std::vector<CoreIdle> cores;
};

// Reads the cpuidle tree under `root`. Never throws, never fails: a missing
// tree yields an empty Snapshot (SPEC §7 degradation). Cores are enumerated
// from <sys>/devices/system/cpu/cpuN regardless of cpuidle presence, so the
// core count survives even when no cpuidle data is readable at all.
Snapshot read_snapshot(const ProcfsRoot& root) noexcept;

// Stateful delta engine mirroring om::CpuDeltaEngine: holds the previous
// residency snapshot and computes per-core busy% against it. First call
// stores the baseline and reports every core unavailable; afterwards each
// core's busy% is (elapsed - idle_delta) / elapsed * 100 with the SPEC §7
// sanity rules:
//   - residency counters that went backwards (counter reset) are nullopt;
//   - a state-count change between ticks (cpuidle driver re-registration)
//     is nullopt — the deltas cannot be matched reliably;
//   - the summed idle delta, converted from microseconds, may not exceed
//     the wall elapsed time (beyond a small jitter slack) — a violation
//     means the residency unit is not what we assume or the counters are
//     garbage, so the core is nullopt instead of a fabricated number;
//   - results are clamped to [0, 100].
// Cores are matched by core_id across ticks (hotplug / renumbering degrades
// that core to nullopt instead of misattributing another core's idle time).
class IdleDeltaEngine {
 public:
  // Feed the current snapshot; returns per-core busy% aligned with
  // cur.cores (nullopt = unavailable per the rules above). elapsed_s is the
  // wall seconds since the previous call; pass <= 0 (or NaN) to mark every
  // core unavailable for this tick — same convention as om::counter_rate.
  std::vector<std::optional<double>> update(const Snapshot& cur,
                                            double elapsed_s);

  void reset() noexcept { prev_.reset(); }
  [[nodiscard]] bool has_previous() const noexcept { return prev_.has_value(); }

 private:
  std::optional<Snapshot> prev_;
};

}  // namespace cpu_idle
}  // namespace om