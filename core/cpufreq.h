// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CPU frequency meter (SPEC §6 frequency display, §7 data-source honesty).
//
// Reads per-core and per-cluster cpufreq state from sysfs:
//
//   <sys>/devices/system/cpu/cpuN/cpufreq/...
//
// On modern kernels cpuN/cpufreq is a symlink to the shared policy dir
// <sys>/devices/system/cpu/cpufreq/policyM — one hardware cluster: cores
// that always share a frequency. This collector walks cpuN/cpufreq, resolves
// each link to its canonical policy dir, and groups cores by policy (the
// same layout handling as om::read_cpufreq), extended with the per-core
// current frequency and the hardware capability range (cpuinfo_min_freq /
// cpuinfo_max_freq) that the frequency meter displays.
//
// Honesty contract (SPEC §7): every node is optional. A missing, unreadable,
// non-numeric, or overflowing node leaves the sentinel (negative float /
// empty string) — never an error, never a fabricated value. Emulators and
// locked-down devices commonly expose nothing here; that renders as "-".
//
// Injectable root (same ProcfsRoot pattern as om_core.hpp) so tests can
// point at fixture sysfs trees.
#pragma once

#include <string>
#include <vector>

#include "core/om_core.hpp"

namespace om::cpufreq {

// Per-core current frequency. Sentinel convention: negative float =
// unavailable (missing/unreadable/garbage node); >= 0 = MHz reading.
struct CoreFreq {
  int core_id = -1;       // sysfs core number (cpuN); >= 0 when produced
  float cur_mhz = -1.0f;  // scaling_cur_freq (kHz -> MHz); < 0 = unavailable
};

// One cpufreq policy = one hardware cluster (cores sharing a frequency).
// Frequencies are MHz; negative float / empty string = unavailable.
struct ClusterFreq {
  std::string policy;  // policy dir basename (e.g. "policy0"); "" = unknown
  std::vector<int> cpus;  // member core ids (sorted, unique)
  float cur_mhz = -1.0f;          // scaling_cur_freq
  float scaling_min_mhz = -1.0f;  // configured floor (governor limit)
  float scaling_max_mhz = -1.0f;  // configured ceiling
  float cpuinfo_min_mhz = -1.0f;  // hardware capability floor
  float cpuinfo_max_mhz = -1.0f;  // hardware capability ceiling
  std::string governor;           // scaling_governor; "" = unavailable
};

struct Snapshot {
  std::vector<CoreFreq> cores;        // sorted by core_id
  std::vector<ClusterFreq> clusters;  // sorted by lowest member core id
};

// Reads the cpufreq tree under `root`. Never throws, never fails: a missing
// tree yields an empty Snapshot (SPEC §7 degradation). Cores without a
// cpufreq dir are omitted from `cores` (the UI maps them to "-").
Snapshot read_snapshot(const ProcfsRoot& root) noexcept;

}  // namespace om::cpufreq