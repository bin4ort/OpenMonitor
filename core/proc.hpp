// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Process collector: /proc/<pid> enumeration for the Process tab (SPEC §5).
//
// Design rules (same as om_core.hpp):
//   §4.4  Injectable procfs root (default "/proc") so tests can point the
//         scanner at a fixture tree directory.
//   §7    Readers never throw: a pid that disappears between readdir and
//         read (process exited) is simply gone; malformed stat/status lines
//         are skipped with error/optional semantics.
//   §7.4  Android hidepid: on Android 8+ (our minSdk 26 baseline) an
//         unprivileged app only sees pids it owns. Enumeration returns
//         exactly what the OS exposes — the result must never be assumed to
//         be the full process list.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "om_core.hpp"

namespace om {

// ---------------------------------------------------------------------------
// One parsed /proc/<pid>/stat line. Fields are 1-based proc(5) numbers; only
// the ones the Process tab needs are extracted (state, utime, stime,
// num_threads, starttime).
// ---------------------------------------------------------------------------
struct ProcStatInfo {
  std::uint64_t pid = 0;        // field 1
  std::string comm;             // field 2, parenthesized — may contain spaces
  std::string state;            // field 3 ("R", "S", "D", ...)
  std::uint64_t utime = 0;      // field 14, user jiffies
  std::uint64_t stime = 0;      // field 15, kernel jiffies
  std::uint64_t threads = 0;    // field 20, num_threads
  std::uint64_t starttime = 0;  // field 22, jiffies after boot — pid-reuse key
};

// /proc/<pid>/status — auxiliary; fields degrade to nullopt independently.
struct ProcStatusInfo {
  std::optional<std::uint64_t> rss_kb;  // VmRSS
  std::optional<std::uint32_t> uid;     // Uid: real uid (first column)
};

// Parse one /proc/<pid>/stat line. comm is parenthesized and may contain
// spaces and even parentheses, so the line is split on the FIRST '(' and the
// LAST ')'. nullopt when the line is malformed (SPEC §7: skip, never throw).
[[nodiscard]] std::optional<ProcStatInfo> parse_proc_stat(std::string_view text) noexcept;

// Parse /proc/<pid>/status ("Key:\tvalue" lines). Never fails; whatever keys
// are present/valid are filled in.
[[nodiscard]] ProcStatusInfo parse_proc_status(std::string_view text) noexcept;

// First NUL-separated token of /proc/<pid>/cmdline, trimmed. nullopt when the
// cmdline is empty (zombies / kernel threads) — callers fall back to comm.
[[nodiscard]] std::optional<std::string> parse_cmdline_first(std::string_view text) noexcept;

// ---------------------------------------------------------------------------
// One process row as published to the UI. cpu_pct is nullopt until a second
// scan of the same pid (with an unchanged starttime) provides a delta.
// ---------------------------------------------------------------------------
struct ProcessRow {
  std::uint64_t pid = 0;
  std::string name;                    // first cmdline token, else comm
  std::string state;                   // single-letter stat state code
  std::optional<double> cpu_pct;       // % of one core; nullopt = unavailable
  std::optional<std::uint64_t> rss_kb; // resident set size
  std::optional<std::uint32_t> uid;
  std::uint64_t threads = 0;
};

// Sort helpers: descending, unavailable values last, pid as tie-breaker.
void sort_processes_by_cpu(std::vector<ProcessRow>& rows) noexcept;
void sort_processes_by_rss(std::vector<ProcessRow>& rows) noexcept;

// ---------------------------------------------------------------------------
// ProcessScanner — enumerates <root>/<pid> directories and keeps a persistent
// pid table across samples so per-process CPU% can be computed from
// (utime + stime) deltas. A pid whose starttime changed between samples was
// recycled by the kernel and is treated as a brand-new process (no delta).
//
// hidepid note (SPEC §7.4): on Android 8+ the kernel only exposes pids of the
// app's own UID to an unprivileged process; scan() returns exactly what the
// OS makes visible and never assumes a complete list.
// ---------------------------------------------------------------------------
class ProcessScanner {
 public:
  explicit ProcessScanner(ProcfsRoot root = ProcfsRoot{}) noexcept
      : root_(std::move(root)) {}

  // One scan of the tree. elapsed_s is the wall-clock seconds since the
  // previous scan (same convention as Sampler::tick). Rows come back in
  // unspecified order — use the sort helpers. First scan (and any scan with
  // elapsed_s <= 0 or non-finite) reports cpu_pct = nullopt.
  [[nodiscard]] std::vector<ProcessRow> scan(double elapsed_s) noexcept;

  // Drop the pid table: the next scan reports cpu_pct = nullopt again.
  void reset() noexcept { prev_.clear(); }

 private:
  struct PrevSample {
    std::uint64_t starttime = 0;
    std::uint64_t ticks = 0;  // utime + stime of the previous scan
  };

  ProcfsRoot root_;
  std::unordered_map<std::uint64_t, PrevSample> prev_;
};

}  // namespace om
