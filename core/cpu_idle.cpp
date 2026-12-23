// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// cpuidle per-core load collector — see core/cpu_idle.h for the contract.
// Layout handling mirrors core/cpufreq.cpp (walk <sys>/devices/system/cpu,
// cpuN entries filtered by numeric id); the residency reader and the delta
// engine mirror core/cpu.cpp's CpuDeltaEngine.
//
// Every sysfs node is optional: missing / unreadable / non-numeric /
// overflowing values stay on the sentinel (empty residency vector -> the
// engine reports nullopt), per SPEC §7. A core whose cpuidle tree is absent
// or only partially readable degrades as a WHOLE core: summing a subset of
// its states would understate idle time and fabricate load.

#include "core/cpu_idle.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/internal.hpp"
#include "core/om_core.hpp"

namespace om::cpu_idle {

namespace {

// Wall-elapsed sanity slack for the residency unit check. The kernel's
// cpuidle residency counters are microsecond-based and advance with the
// same monotonic clock family the sampler's elapsed time uses, but the two
// read paths are not atomic with respect to each other: a tick boundary
// landing mid-read can make the summed idle delta exceed the elapsed window
// by a small amount on an otherwise perfectly healthy core. The slack is
// deliberately tiny (50 ms): a genuine unit mismatch (e.g. a kernel exposing
// nanoseconds) overshoots by orders of magnitude and must degrade instead.
constexpr double kUnitCheckSlackS = 0.05;

}  // namespace

Snapshot read_snapshot(const ProcfsRoot& root) noexcept {
  Snapshot out;
  const std::string cpu_base = root.sys_path("devices/system/cpu");

  // Deterministic order: sort cpu entries (lexicographic; numeric ids are
  // re-sorted at the end anyway). Non-cpu entries (the sibling "cpufreq"
  // policy container, "notacpu", ...) fail the id parse below and are
  // skipped — same filter as core/cpufreq.cpp.
  auto entries = internal::list_dir(cpu_base);
  std::sort(entries.begin(), entries.end());

  for (const std::string& entry : entries) {
    if (entry.size() <= 3 || entry.compare(0, 3, "cpu") != 0) continue;
    auto id = internal::parse_u64(std::string_view(entry).substr(3));
    if (!id || *id > static_cast<std::uint64_t>(INT32_MAX)) continue;

    CoreIdle ci;
    ci.core_id = static_cast<int>(*id);

    const std::string idle_dir = cpu_base + "/" + entry + "/cpuidle";
    if (internal::path_is_dir(idle_dir)) {
      // Enumerate stateM dirs (state0..stateN). A state without a readable
      // residency node poisons the whole core (see header note); non-state
      // entries inside cpuidle/ (vendor extras) are ignored like the
      // cpufreq walker ignores non-cpu entries.
      auto states = internal::list_dir(idle_dir);
      std::vector<std::pair<int, std::string>> numbered;
      numbered.reserve(states.size());
      for (const std::string& st : states) {
        if (st.size() <= 5 || st.compare(0, 5, "state") != 0) continue;
        auto num = internal::parse_u64(std::string_view(st).substr(5));
        if (!num || *num > static_cast<std::uint64_t>(INT32_MAX)) continue;
        numbered.emplace_back(static_cast<int>(*num), st);
      }
      // Order by state number so slot i always means stateM with M == i's
      // rank — the delta engine matches slots positionally across ticks.
      std::sort(numbered.begin(), numbered.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });

      bool all_ok = !numbered.empty();
      for (const auto& [num, name] : numbered) {
        auto text =
            internal::read_file(idle_dir + "/" + name + "/residency");
        auto us = text ? internal::parse_u64(internal::trim(*text))
                       : std::nullopt;
        if (!us) {
          all_ok = false;
          break;
        }
        ci.residency_us.push_back(*us);
      }
      if (!all_ok) ci.residency_us.clear();  // sentinel: whole core degrades
    }
    // No cpuidle dir (or nothing readable) -> empty residency vector, which
    // is the sentinel. The core still gets a slot: the data layer maps
    // per-core frequency by core id and expects position<->id alignment.
    out.cores.push_back(std::move(ci));
  }

  std::sort(out.cores.begin(), out.cores.end(),
            [](const CoreIdle& a, const CoreIdle& b) {
              return a.core_id < b.core_id;
            });
  return out;
}

std::vector<std::optional<double>> IdleDeltaEngine::update(
    const Snapshot& cur, double elapsed_s) {
  std::vector<std::optional<double>> out;

  // First-tick semantics mirror om::CpuDeltaEngine exactly: with no previous
  // sample there is nothing to difference against, so the vector stays EMPTY
  // (the baseline is stored for the next tick). The data layer keys core
  // count off core_busy_pct.size(), so an empty vector degrades to the
  // "per-core data unavailable" placeholder rather than N fabricated cells.
  if (prev_) {
    const Snapshot& prev = *prev_;
    out.reserve(cur.cores.size());

    // A non-positive (or NaN) elapsed window cannot be divided by: every
    // core is unavailable this tick, same convention as om::counter_rate.
    const bool interval_ok = elapsed_s > 0.0;

    for (const CoreIdle& c : cur.cores) {
      std::optional<double> busy;

      if (interval_ok) {
        // Match the previous sample by core id so hotplug / renumbering
        // degrades to "unavailable" for that core instead of misattributing
        // another core's idle time.
        const CoreIdle* p = nullptr;
        if (c.core_id >= 0) {
          for (const CoreIdle& pc : prev.cores) {
            if (pc.core_id == c.core_id) {
              p = &pc;
              break;
            }
          }
        }

        if (p && !c.residency_us.empty() && !p->residency_us.empty() &&
            c.residency_us.size() == p->residency_us.size()) {
          // Summed residency growth across all states, in microseconds.
          std::uint64_t idle_delta_us = 0;
          bool valid = true;
          for (std::size_t i = 0; i < c.residency_us.size(); ++i) {
            if (c.residency_us[i] < p->residency_us[i]) {
              valid = false;  // counter reset (or core re-registered)
              break;
            }
            const std::uint64_t delta = c.residency_us[i] - p->residency_us[i];
            // Overflow guard: a garbage node (e.g. U64_MAX) would wrap the
            // sum and could sneak past the unit check below as a small
            // value — treat wrap as invalid instead.
            if (delta > std::numeric_limits<std::uint64_t>::max() - idle_delta_us) {
              valid = false;
              break;
            }
            idle_delta_us += delta;
          }

          if (valid) {
            // Unit sanity (SPEC §7): idle time cannot exceed wall elapsed
            // beyond the documented slack. A violation means the residency
            // unit is not microseconds or the counters are garbage ->
            // unavailable, never a fabricated number.
            const double idle_s = static_cast<double>(idle_delta_us) * 1e-6;
            if (idle_s <= elapsed_s + kUnitCheckSlackS) {
              double busy_pct = 100.0 * (elapsed_s - idle_s) / elapsed_s;
              if (busy_pct < 0.0) busy_pct = 0.0;  // clamp (slack overshoot)
              if (busy_pct > 100.0) busy_pct = 100.0;
              busy = busy_pct;
            }
          }
        }
      }
      out.push_back(busy);
    }
  }

  prev_ = cur;
  return out;
}

}  // namespace om::cpu_idle