// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CPU frequency collector — see core/cpufreq.h for the contract. Layout
// handling mirrors core/cpu.cpp's read_cpufreq (walk cpu*/cpufreq, group by
// symlink-resolved policy dir); this TU adds the per-core current frequency
// and the cpuinfo_min/max hardware range for the frequency meter (SPEC §6).
//
// Every sysfs node is optional: missing / unreadable / non-numeric /
// overflowing values stay on the sentinel (-1 / ""), per SPEC §7. 0 is a
// valid reading (0 MHz) and is reported as such.

#include "core/cpufreq.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/internal.hpp"

namespace om::cpufreq {

namespace {

// One freq node (kHz) -> MHz float. nullopt on missing/unreadable/garbage/
// overflow (strict parse: trimmed, all digits). Never fabricates.
std::optional<float> read_mhz_node(const std::string& dir,
                                   const char* node) {
  auto text = internal::read_file(dir + "/" + node);
  if (!text) return std::nullopt;
  auto khz = internal::parse_u64(internal::trim(*text));
  if (!khz) return std::nullopt;
  return static_cast<float>(*khz / 1000.0);
}

struct PolicyGroup {
  std::string canonical;  // symlink-resolved policy dir (grouping key)
  std::string policy;     // basename of the canonical dir
  std::vector<int> cpus;  // member core ids (sorted, unique)
  float cur_mhz = -1.0f;
  float scaling_min_mhz = -1.0f;
  float scaling_max_mhz = -1.0f;
  float cpuinfo_min_mhz = -1.0f;
  float cpuinfo_max_mhz = -1.0f;
  std::string governor;  // empty when unreadable
};

}  // namespace

Snapshot read_snapshot(const ProcfsRoot& root) noexcept {
  Snapshot out;
  std::vector<PolicyGroup> groups;
  const std::string cpu_base = root.sys_path("devices/system/cpu");

  // Deterministic order: sort cpu entries (lexicographic; numeric ids are
  // re-sorted at the end anyway). Non-cpu entries (e.g. the sibling "cpufreq"
  // policy dir) fail the id parse below and are skipped.
  auto entries = internal::list_dir(cpu_base);
  std::sort(entries.begin(), entries.end());

  for (const std::string& entry : entries) {
    if (entry.size() <= 3 || entry.compare(0, 3, "cpu") != 0) continue;
    auto id = internal::parse_u64(std::string_view(entry).substr(3));
    if (!id || *id > static_cast<std::uint64_t>(INT32_MAX)) continue;
    const int core_id = static_cast<int>(*id);

    const std::string freq_dir = cpu_base + "/" + entry + "/cpufreq";
    if (!internal::path_is_dir(freq_dir)) continue;  // no cpufreq for this core

    // Per-core current frequency, read through the core's OWN path: when
    // cpuN/cpufreq is a symlink this equals the policy value; a kernel that
    // exposes per-cpu dirs reports per-cpu values. Missing -> sentinel.
    CoreFreq cf;
    cf.core_id = core_id;
    if (auto mhz = read_mhz_node(freq_dir, "scaling_cur_freq")) {
      cf.cur_mhz = *mhz;
    }
    out.cores.push_back(cf);

    // Group key: canonical (symlink-resolved) policy dir. If resolution
    // fails, fall back to the path itself so we still report something.
    const std::string key =
        internal::canonical_path(freq_dir).value_or(freq_dir);
    PolicyGroup* g = nullptr;
    for (auto& cand : groups) {
      if (cand.canonical == key) {
        g = &cand;
        break;
      }
    }
    if (g == nullptr) {
      groups.push_back(PolicyGroup{});
      g = &groups.back();
      g->canonical = key;
      g->policy = internal::basename_of(key);
      // Cluster-level nodes are read once, from the canonical dir.
      if (auto v = read_mhz_node(g->canonical, "scaling_cur_freq")) {
        g->cur_mhz = *v;
      }
      if (auto v = read_mhz_node(g->canonical, "scaling_min_freq")) {
        g->scaling_min_mhz = *v;
      }
      if (auto v = read_mhz_node(g->canonical, "scaling_max_freq")) {
        g->scaling_max_mhz = *v;
      }
      if (auto v = read_mhz_node(g->canonical, "cpuinfo_min_freq")) {
        g->cpuinfo_min_mhz = *v;
      }
      if (auto v = read_mhz_node(g->canonical, "cpuinfo_max_freq")) {
        g->cpuinfo_max_mhz = *v;
      }
      if (auto gov = internal::read_file(g->canonical + "/scaling_governor")) {
        g->governor = internal::trim(*gov);
      }
    }
    if (std::find(g->cpus.begin(), g->cpus.end(), core_id) == g->cpus.end()) {
      g->cpus.push_back(core_id);
    }
  }

  out.clusters.reserve(groups.size());
  for (auto& g : groups) {
    std::sort(g.cpus.begin(), g.cpus.end());
    ClusterFreq c;
    c.policy = std::move(g.policy);
    c.cpus = std::move(g.cpus);
    c.cur_mhz = g.cur_mhz;
    c.scaling_min_mhz = g.scaling_min_mhz;
    c.scaling_max_mhz = g.scaling_max_mhz;
    c.cpuinfo_min_mhz = g.cpuinfo_min_mhz;
    c.cpuinfo_max_mhz = g.cpuinfo_max_mhz;
    c.governor = std::move(g.governor);
    out.clusters.push_back(std::move(c));
  }

  // Stable, human-friendly order.
  std::sort(out.cores.begin(), out.cores.end(), [](const CoreFreq& a,
                                                   const CoreFreq& b) {
    return a.core_id < b.core_id;
  });
  std::sort(out.clusters.begin(), out.clusters.end(),
            [](const ClusterFreq& a, const ClusterFreq& b) {
              const int amin = a.cpus.empty() ? INT32_MAX : a.cpus.front();
              const int bmin = b.cpus.empty() ? INT32_MAX : b.cpus.front();
              if (amin != bmin) return amin < bmin;
              return a.policy < b.policy;
            });
  return out;
}

}  // namespace om::cpufreq