// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CPU collectors: /proc/stat, /proc/loadavg, cpufreq sysfs, thermal zones.
// SPEC §7 is the authoritative source list. Every reader degrades missing or
// garbage input to "unavailable" (nullopt / empty) and never throws.

#include "om_core.hpp"

#include <algorithm>
#include <cctype>

#if defined(__ANDROID__)
// Issue #8 diagnostics (feat/cpu-diag): log what the APP PROCESS actually
// sees when it reads /proc/stat. The CPU tab reports zero cores on the API
// 37 emulator while every other collector in the same sampler tick works,
// so the per-tick probe below captures open/read errno, byte counts, the
// first bytes of content, the parser verdict and the delta-engine state.
// Tag "OpenMonitor", prefix "diag:". Removed once the root cause lands.
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

#include <android/log.h>
#endif

#include "internal.hpp"

namespace om {

namespace {

#if defined(__ANDROID__)
constexpr const char* kDiagTag = "OpenMonitor";

// Standalone errno-capturing replica of internal::read_file for /proc/stat:
// reports fopen/fstat/fread outcomes plus the first line of content, so a
// failure here is attributable to a specific syscall.
void DiagLogStatProbe(const std::string& path) {
  errno = 0;
  FILE* f = std::fopen(path.c_str(), "r");
  if (f == nullptr) {
    __android_log_print(ANDROID_LOG_WARN, kDiagTag,
                        "diag: stat probe: fopen(%s) FAILED errno=%d",
                        path.c_str(), errno);
    return;
  }

  struct stat st {};
  errno = 0;
  const bool fstat_ok = (::fstat(fileno(f), &st) == 0);
  const int fstat_errno = errno;

  char head[96];
  head[0] = '\0';
  bool have_head = false;
  std::size_t total = 0;
  bool ferror_seen = false;
  char buf[4096];
  for (;;) {
    errno = 0;
    const std::size_t n = std::fread(buf, 1, sizeof(buf), f);
    if (n > 0) {
      total += n;
      if (!have_head) {
        have_head = true;
        const std::size_t m = n < sizeof(head) - 1 ? n : sizeof(head) - 1;
        std::memcpy(head, buf, m);
        head[m] = '\0';
      }
    }
    if (n < sizeof(buf)) {
      if (std::ferror(f) != 0) ferror_seen = true;
      break;
    }
  }
  if (char* nl = std::strchr(head, '\n')) *nl = '\0';
  std::fclose(f);

  __android_log_print(
      ANDROID_LOG_WARN, kDiagTag,
      "diag: stat probe: %s fstat_ok=%d fstat_errno=%d is_dir=%d bytes=%zu "
      "ferror=%d head=[%s]",
      path.c_str(), fstat_ok ? 1 : 0, fstat_errno,
      (fstat_ok && S_ISDIR(st.st_mode)) ? 1 : 0, total, ferror_seen ? 1 : 0,
      head);
}
#endif  // __ANDROID__

using internal::all_digits;
using internal::parse_i64;
using internal::parse_u64;
using internal::split_lines;
using internal::split_ws;
using internal::trim;

// Parse the 8 (or 10, with guest/guest_nice ignored) jiffy fields of a
// /proc/stat cpu line. Returns nullopt when fewer than 4 numeric fields are
// present (a line we cannot interpret at all).
std::optional<CpuJiffies> parse_cpu_line(const std::vector<std::string>& toks) {
  // toks[0] is the "cpu"/"cpuN" label; fields start at index 1.
  std::vector<std::uint64_t> vals;
  vals.reserve(10);
  for (std::size_t i = 1; i < toks.size() && vals.size() < 10; ++i) {
    auto v = parse_u64(toks[i]);
    if (!v) break;  // first non-numeric token ends the field list
    vals.push_back(*v);
  }
  if (vals.size() < 4) return std::nullopt;  // user, nice, system, idle minimum

  CpuJiffies j;
  j.user = vals[0];
  j.nice = vals[1];
  j.system = vals[2];
  j.idle = vals[3];
  if (vals.size() > 4) j.iowait = vals[4];
  if (vals.size() > 5) j.irq = vals[5];
  if (vals.size() > 6) j.softirq = vals[6];
  if (vals.size() > 7) j.steal = vals[7];
  // vals[8], vals[9] are guest/guest_nice: already included in `user` by the
  // kernel, deliberately not added to total().
  return j;
}

}  // namespace

CpuStatSample parse_cpu_stat(std::string_view text) noexcept {
  CpuStatSample out;
  for (const std::string& line : split_lines(text)) {
    auto toks = split_ws(line);
    if (toks.empty()) continue;
    const std::string& label = toks[0];

    if (label == "cpu") {
      if (auto j = parse_cpu_line(toks)) out.total = *j;
      continue;
    }
    if (label.size() > 3 && label.compare(0, 3, "cpu") == 0 &&
        all_digits(std::string_view(label).substr(3))) {
      auto id = parse_u64(std::string_view(label).substr(3));
      auto j = parse_cpu_line(toks);
      // An unusable core id (garbage / out of range) skips the whole line:
      // a mis-tagged core would poison every later delta match.
      if (id && j && *id <= static_cast<std::uint64_t>(INT32_MAX)) {
        out.cores.push_back(CpuCoreSample{static_cast<int>(*id), *j});
      }
      continue;
    }
    if (label == "ctxt") {
      if (toks.size() >= 2) {
        if (auto v = parse_u64(toks[1])) out.ctxt = *v;
      }
      continue;
    }
    if (label == "intr") {
      // "intr <total> <per-interrupt...>" — only the total matters for rates.
      if (toks.size() >= 2) {
        if (auto v = parse_u64(toks[1])) out.intr = *v;
      }
      continue;
    }
    // btime, processes, procs_running, softirq, page, swap, ... — ignored.
  }
  // ok = "usable CPU counter data was obtained". A readable-but-empty or
  // readable-but-garbage file yields ok=false (metric unavailable, SPEC §7).
  out.ok = out.total.has_value() || !out.cores.empty();
  return out;
}

CpuStatSample read_cpu_stat(const ProcfsRoot& root) noexcept {
  const std::string path = root.proc_path("stat");
#if defined(__ANDROID__)
  DiagLogStatProbe(path);  // issue #8: errno/bytes/content the app sees
#endif
  auto text = internal::read_file(path);
#if defined(__ANDROID__)
  __android_log_print(ANDROID_LOG_WARN, kDiagTag, "diag: read_file(%s) -> %s",
                      path.c_str(), text ? "ok" : "nullopt");
#endif
  if (!text) return CpuStatSample{};  // ok=false: node missing/unreadable
  CpuStatSample out = parse_cpu_stat(*text);
#if defined(__ANDROID__)
  __android_log_print(
      ANDROID_LOG_WARN, kDiagTag,
      "diag: parse_cpu_stat: ok=%d total=%d cores=%zu ctxt=%d intr=%d "
      "text_bytes=%zu",
      out.ok ? 1 : 0, out.total.has_value() ? 1 : 0, out.cores.size(),
      out.ctxt.has_value() ? 1 : 0, out.intr.has_value() ? 1 : 0,
      text->size());
#endif
  return out;
}

// ---------------------------------------------------------------------------
// loadavg
// ---------------------------------------------------------------------------

std::optional<LoadAvg> parse_loadavg(std::string_view text) noexcept {
  auto toks = split_ws(text);
  if (toks.size() < 3) return std::nullopt;
  auto l1 = internal::parse_double(toks[0]);
  auto l5 = internal::parse_double(toks[1]);
  auto l15 = internal::parse_double(toks[2]);
  if (!l1 || !l5 || !l15) return std::nullopt;

  LoadAvg out;
  out.l1 = *l1;
  out.l5 = *l5;
  out.l15 = *l15;

  // "running/total" field, e.g. "2/1749".
  if (toks.size() >= 4) {
    const std::string& rt = toks[3];
    const std::size_t slash = rt.find('/');
    if (slash != std::string::npos) {
      auto running = parse_u64(std::string_view(rt).substr(0, slash));
      auto total = parse_u64(std::string_view(rt).substr(slash + 1));
      if (running && *running <= static_cast<std::uint64_t>(INT32_MAX)) {
        out.running_processes = static_cast<int>(*running);
      }
      if (total && *total <= static_cast<std::uint64_t>(INT32_MAX)) {
        out.total_processes = static_cast<int>(*total);
      }
    }
  }
  if (toks.size() >= 5) {
    if (auto pid = parse_i64(toks[4]); pid && *pid >= 0 &&
        *pid <= static_cast<std::int64_t>(INT32_MAX)) {
      out.last_pid = static_cast<int>(*pid);
    }
  }
  return out;
}

std::optional<LoadAvg> read_loadavg(const ProcfsRoot& root) noexcept {
  auto text = internal::read_file(root.proc_path("loadavg"));
  if (!text) return std::nullopt;
  return parse_loadavg(*text);
}

// ---------------------------------------------------------------------------
// cpufreq (sysfs)
//
// Layout on modern kernels: /sys/devices/system/cpu/cpuN/cpufreq is a symlink
// to /sys/devices/system/cpu/cpufreq/policyM. We walk cpu*/cpufreq, resolve
// each to its canonical policy dir, and group CPUs by policy. Missing nodes
// are tolerated: a policy with no readable scaling_cur_freq simply reports
// nullopt for that field.
// ---------------------------------------------------------------------------

namespace {

struct PolicyGroup {
  std::string policy;         // basename of the canonical policy dir
  std::vector<int> cpus;      // member core ids (sorted, unique)
  std::optional<std::uint64_t> cur_freq_khz;
  std::optional<std::uint64_t> max_freq_khz;
  std::optional<std::uint64_t> min_freq_khz;
  std::string governor;       // empty when unreadable
  std::string canonical;      // resolved policy dir (grouping key)
};

std::optional<std::uint64_t> read_freq_node(const std::string& dir,
                                            const char* node) {
  auto text = internal::read_file(dir + "/" + node);
  if (!text) return std::nullopt;
  return parse_u64(trim(*text));
}

}  // namespace

std::vector<CpuFreqPolicy> read_cpufreq(const ProcfsRoot& root) noexcept {
  std::vector<PolicyGroup> groups;
  const std::string cpu_base = root.sys_path("devices/system/cpu");

  // Deterministic order: sort cpu entries numerically when possible.
  auto entries = internal::list_dir(cpu_base);
  std::sort(entries.begin(), entries.end());

  for (const std::string& entry : entries) {
    if (entry.size() <= 3 || entry.compare(0, 3, "cpu") != 0) continue;
    auto id = parse_u64(std::string_view(entry).substr(3));
    if (!id || *id > static_cast<std::uint64_t>(INT32_MAX)) continue;
    const std::string freq_dir = cpu_base + "/" + entry + "/cpufreq";
    if (!internal::path_is_dir(freq_dir)) continue;  // missing or not a dir

    // Group key: canonical (symlink-resolved) policy directory. If resolution
    // fails, fall back to the path itself so we still report something.
    std::string key = internal::canonical_path(freq_dir).value_or(freq_dir);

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
      g->canonical = std::move(key);
      g->policy = internal::basename_of(g->canonical);
      // Read policy-level nodes once, from the canonical dir.
      g->cur_freq_khz = read_freq_node(g->canonical, "scaling_cur_freq");
      g->max_freq_khz = read_freq_node(g->canonical, "scaling_max_freq");
      g->min_freq_khz = read_freq_node(g->canonical, "scaling_min_freq");
      if (auto gov = internal::read_file(g->canonical + "/scaling_governor")) {
        g->governor = trim(*gov);
      }
    }
    if (std::find(g->cpus.begin(), g->cpus.end(), static_cast<int>(*id)) ==
        g->cpus.end()) {
      g->cpus.push_back(static_cast<int>(*id));
    }
  }

  std::vector<CpuFreqPolicy> out;
  out.reserve(groups.size());
  for (auto& g : groups) {
    std::sort(g.cpus.begin(), g.cpus.end());
    CpuFreqPolicy p;
    p.policy = std::move(g.policy);
    p.cpus = std::move(g.cpus);
    p.cur_freq_khz = g.cur_freq_khz;
    p.max_freq_khz = g.max_freq_khz;
    p.min_freq_khz = g.min_freq_khz;
    p.governor = std::move(g.governor);
    out.push_back(std::move(p));
  }
  // Stable, human-friendly order: by lowest member core id.
  std::sort(out.begin(), out.end(), [](const CpuFreqPolicy& a,
                                       const CpuFreqPolicy& b) {
    const int amin = a.cpus.empty() ? INT32_MAX : a.cpus.front();
    const int bmin = b.cpus.empty() ? INT32_MAX : b.cpus.front();
    if (amin != bmin) return amin < bmin;
    return a.policy < b.policy;
  });
  return out;
}

// ---------------------------------------------------------------------------
// thermal zones (sysfs)
// ---------------------------------------------------------------------------

bool thermal_type_is_cpu_soc(std::string_view type) noexcept {
  // Case-insensitive substring match on "cpu" or "soc" (SPEC §7).
  auto contains = [](std::string_view hay, const char* needle) {
    const std::size_t n = std::string_view(needle).size();
    if (hay.size() < n) return false;
    for (std::size_t i = 0; i + n <= hay.size(); ++i) {
      bool match = true;
      for (std::size_t j = 0; j < n; ++j) {
        char h = hay[i + j];
        if (std::tolower(static_cast<unsigned char>(h)) != needle[j]) {
          match = false;
          break;
        }
      }
      if (match) return true;
    }
    return false;
  };
  return contains(type, "cpu") || contains(type, "soc");
}

std::vector<ThermalZone> read_thermal_zones(const ProcfsRoot& root) noexcept {
  std::vector<ThermalZone> out;
  const std::string tz_base = root.sys_path("class/thermal");
  auto entries = internal::list_dir(tz_base);
  std::sort(entries.begin(), entries.end());

  for (const std::string& entry : entries) {
    if (entry.compare(0, 12, "thermal_zone") != 0) continue;
    const std::string zdir = tz_base + "/" + entry;
    if (!internal::path_is_dir(zdir)) continue;

    ThermalZone z;
    z.name = entry;
    if (auto t = internal::read_file(zdir + "/type")) z.type = trim(*t);
    if (auto t = internal::read_file(zdir + "/temp")) {
      // Kernel reports milli-degrees Celsius (can be negative on some zones).
      if (auto milli = parse_i64(trim(*t))) {
        z.temp_celsius = static_cast<double>(*milli) / 1000.0;
      }
    }
    out.push_back(std::move(z));
  }
  return out;
}

std::vector<ThermalZone> read_thermal_cpu_soc(const ProcfsRoot& root) noexcept {
  std::vector<ThermalZone> out;
  for (auto& z : read_thermal_zones(root)) {
    if (thermal_type_is_cpu_soc(z.type)) out.push_back(std::move(z));
  }
  return out;
}

// ---------------------------------------------------------------------------
// Delta primitives (reused later by the network workstream for rx/tx rates).
// ---------------------------------------------------------------------------

std::optional<double> cpu_busy_pct(const CpuJiffies& prev,
                                   const CpuJiffies& cur) noexcept {
  const std::uint64_t total_delta =
      cur.total() >= prev.total() ? cur.total() - prev.total() : 0;
  if (total_delta == 0) return std::nullopt;  // zero interval / no ticks
  const std::uint64_t busy_delta =
      cur.busy() >= prev.busy() ? cur.busy() - prev.busy() : 0;
  double pct = 100.0 * static_cast<double>(busy_delta) /
               static_cast<double>(total_delta);
  if (pct < 0.0) pct = 0.0;
  if (pct > 100.0) pct = 100.0;
  return pct;
}

std::optional<double> counter_rate(std::uint64_t prev, std::uint64_t cur,
                                   double elapsed_s) noexcept {
  if (!(elapsed_s > 0.0)) return std::nullopt;  // also catches NaN
  if (cur < prev) return std::nullopt;          // counter reset
  return static_cast<double>(cur - prev) / elapsed_s;
}

CpuUsage CpuDeltaEngine::update(const CpuStatSample& cur,
                                double elapsed_s) {
#if defined(__ANDROID__)
  __android_log_print(
      ANDROID_LOG_WARN, kDiagTag,
      "diag: cpu engine: had_prev=%d cur.ok=%d cur.cores=%zu cur.total=%d "
      "elapsed=%.3f",
      prev_.has_value() ? 1 : 0, cur.ok ? 1 : 0, cur.cores.size(),
      cur.total.has_value() ? 1 : 0, elapsed_s);
#endif
  CpuUsage usage;
  if (prev_) {
    const CpuStatSample& prev = *prev_;

    if (prev.total && cur.total) {
      usage.total_busy_pct = cpu_busy_pct(*prev.total, *cur.total);
    }

    // Match previous per-core samples by core id so hotplug / renumbering
    // degrades to "unavailable" for that core instead of misattributing.
    usage.core_busy_pct.reserve(cur.cores.size());
    for (const auto& c : cur.cores) {
      const CpuCoreSample* p = nullptr;
      if (c.core_id >= 0) {
        for (const auto& pc : prev.cores) {
          if (pc.core_id == c.core_id) {
            p = &pc;
            break;
          }
        }
      }
      usage.core_busy_pct.push_back(
          p ? cpu_busy_pct(p->times, c.times) : std::nullopt);
    }

    usage.ctxt_rate =
        prev.ctxt && cur.ctxt ? counter_rate(*prev.ctxt, *cur.ctxt, elapsed_s)
                              : std::nullopt;
    usage.intr_rate =
        prev.intr && cur.intr ? counter_rate(*prev.intr, *cur.intr, elapsed_s)
                              : std::nullopt;
  }
#if defined(__ANDROID__)
  __android_log_print(
      ANDROID_LOG_WARN, kDiagTag,
      "diag: cpu engine: -> total_busy_pct=%s core_busy_pct=%zu",
      usage.total_busy_pct.has_value() ? "set" : "nullopt",
      usage.core_busy_pct.size());
#endif
  prev_ = cur;
  return usage;
}

}  // namespace om