// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Sampler: one tick = read every §7 node, fold counters through the delta
// engine, publish an immutable snapshot into the fixed-capacity history ring.
// Designed for a single sampler thread (SPEC §5); readers never block.

#include "om_core.hpp"

#include <utility>

namespace om {

const Snapshot& Sampler::tick(double elapsed_s) {
  Snapshot snap;
  snap.timestamp_s = monotonic_seconds();

  // --- CPU -----------------------------------------------------------------
  CpuStatSample stat = read_cpu_stat(root_);
  CpuUsage usage = cpu_engine_.update(stat, elapsed_s);

  snap.cpu.total_busy_pct = usage.total_busy_pct;
  snap.cpu.core_busy_pct = std::move(usage.core_busy_pct);
  snap.cpu.ctxt_rate = usage.ctxt_rate;
  snap.cpu.intr_rate = usage.intr_rate;
  snap.cpu.ctxt = stat.ctxt;
  snap.cpu.intr = stat.intr;

  // Per-core load fallback (SPEC §7, issue #8): when /proc/stat's cpuN lines
  // are unreadable — SELinux-blocked for untrusted_app on Android — derive
  // per-core busy% from cpuidle residency deltas instead. The jiffy engine
  // stays the authority whenever it has per-core data (never mixed); the
  // idle engine keeps its own baseline with the same first-tick "unavailable"
  // semantics, and degrades core-by-core to nullopt where cpuidle is absent
  // or the numbers fail the sanity rules (the API-37 emulator has no cpuidle
  // tree at all -> honest "-").
  if (stat.cores.empty()) {
    const cpu_idle::Snapshot idle = cpu_idle::read_snapshot(root_);
    snap.cpu.core_busy_pct = idle_engine_.update(idle, elapsed_s);
  }

  snap.cpu.cpufreq = read_cpufreq(root_);
  snap.cpu.thermal = read_thermal_cpu_soc(root_);
  snap.cpu.loadavg = read_loadavg(root_);

  // --- Memory ---------------------------------------------------------------
  snap.mem.info = read_meminfo(root_);
  snap.mem.swaps = read_swaps(root_);
  snap.mem.vmstat = read_vmstat(root_);

  // --- System ----------------------------------------------------------------
  snap.uptime_s = read_uptime(root_);

  // Publish: move into the ring (no snapshot copy), then point latest at the
  // slot we just wrote. Ring storage is a stable std::array, so the reference
  // stays valid until this slot is overwritten kHistoryCapacity ticks later.
  history_.push(std::move(snap));
  latest_ptr_ = &history_.newest();
  return *latest_ptr_;
}

const Snapshot& Sampler::tick() {
  const double now = monotonic_seconds();
  double elapsed = 0.0;
  if (have_last_tick_) elapsed = now - last_tick_s_;
  last_tick_s_ = now;
  have_last_tick_ = true;
  return tick(elapsed);
}

const Snapshot& Sampler::latest() const noexcept {
  static const Snapshot kEmpty{};
  return latest_ptr_ ? *latest_ptr_ : kEmpty;
}

}  // namespace om