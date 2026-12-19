// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Process collector implementation. SPEC §7 is the source-of-truth table
// (/proc/<pid>/stat, /status, /cmdline); every reader degrades to
// nullopt/empty on missing or malformed input and never throws (§7).
//
// hidepid (SPEC §7.4): on Android 8+ an unprivileged app only sees pids of
// its own UID, so enumeration below deliberately makes no assumption about
// completeness — it reports exactly what the OS exposes.

#include "proc.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_set>

#include <unistd.h>

#include "internal.hpp"

namespace om {

namespace {

using internal::all_digits;
using internal::parse_u64;
using internal::split_lines;
using internal::split_ws;
using internal::trim;

// Clock ticks per second (sysconf(_SC_CLK_TCK)); the kernel's jiffy rate.
// Falls back to the traditional 100 Hz if sysconf ever fails.
double clock_ticks_per_second() noexcept {
  static const double hz = [] {
    const long v = ::sysconf(_SC_CLK_TCK);
    return (v > 0) ? static_cast<double>(v) : 100.0;
  }();
  return hz;
}

}  // namespace

// ---------------------------------------------------------------------------
// /proc/<pid>/stat — "pid (comm) state ppid ... utime stime ... threads ...
// starttime ...". comm may contain spaces and parentheses, so split on the
// first '(' and the last ')'; everything after is whitespace-separated with
// state at index 0 (field 3).
// ---------------------------------------------------------------------------

std::optional<ProcStatInfo> parse_proc_stat(std::string_view text) noexcept {
  const std::size_t open = text.find('(');
  const std::size_t close = text.rfind(')');
  if (open == std::string_view::npos || close == std::string_view::npos ||
      close < open) {
    return std::nullopt;  // no parenthesized comm: malformed, skip
  }

  ProcStatInfo out;
  const auto pid = parse_u64(trim(text.substr(0, open)));
  if (!pid) return std::nullopt;
  out.pid = *pid;
  out.comm = std::string(text.substr(open + 1, close - open - 1));

  // Fields after comm: state(0) ppid(1) ... utime(11) stime(12) ...
  // num_threads(17) itrealvalue(18) starttime(19).
  const auto toks = split_ws(text.substr(close + 1));
  if (toks.size() < 20) return std::nullopt;  // truncated line: skip

  out.state = toks[0];
  const auto utime = parse_u64(toks[11]);
  const auto stime = parse_u64(toks[12]);
  const auto threads = parse_u64(toks[17]);
  const auto starttime = parse_u64(toks[19]);
  if (!utime || !stime || !threads || !starttime) return std::nullopt;
  out.utime = *utime;
  out.stime = *stime;
  out.threads = *threads;
  out.starttime = *starttime;
  return out;
}

// ---------------------------------------------------------------------------
// /proc/<pid>/status — "Key:\tvalue" lines; only VmRSS and Uid matter.
// ---------------------------------------------------------------------------

ProcStatusInfo parse_proc_status(std::string_view text) noexcept {
  ProcStatusInfo out;
  for (const std::string& line : split_lines(text)) {
    const std::size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    const std::string_view key =
        trim(std::string_view(line).substr(0, colon));
    std::string_view rest(line);
    rest.remove_prefix(colon + 1);
    const auto toks = split_ws(rest);
    if (toks.empty()) continue;

    if (key == "VmRSS") {
      if (auto v = parse_u64(toks[0])) out.rss_kb = *v;
    } else if (key == "Uid") {
      // "Uid:\treal\teffective\tsaved\tfs" — the real uid is the first.
      if (auto v = parse_u64(toks[0])) {
        if (*v <= static_cast<std::uint64_t>(UINT32_MAX)) {
          out.uid = static_cast<std::uint32_t>(*v);
        }
      }
    }
    // All other status keys are ignored for v1.
  }
  return out;
}

// ---------------------------------------------------------------------------
// /proc/<pid>/cmdline — NUL-separated argv; the first token is the display
// name. Empty for zombie/kernel threads -> caller falls back to comm.
// ---------------------------------------------------------------------------

std::optional<std::string> parse_cmdline_first(std::string_view text) noexcept {
  const std::size_t nul = text.find('\0');
  std::string_view first =
      (nul == std::string_view::npos) ? text : text.substr(0, nul);
  first = trim(first);
  if (first.empty()) return std::nullopt;
  return std::string(first);
}

// ---------------------------------------------------------------------------
// Sort helpers — descending, unavailable values last, pid tie-breaker.
// ---------------------------------------------------------------------------

void sort_processes_by_cpu(std::vector<ProcessRow>& rows) noexcept {
  std::stable_sort(rows.begin(), rows.end(),
                   [](const ProcessRow& a, const ProcessRow& b) {
                     if (a.cpu_pct.has_value() != b.cpu_pct.has_value()) {
                       return a.cpu_pct.has_value();
                     }
                     if (a.cpu_pct && b.cpu_pct && *a.cpu_pct != *b.cpu_pct) {
                       return *a.cpu_pct > *b.cpu_pct;
                     }
                     return a.pid < b.pid;
                   });
}

void sort_processes_by_rss(std::vector<ProcessRow>& rows) noexcept {
  std::stable_sort(rows.begin(), rows.end(),
                   [](const ProcessRow& a, const ProcessRow& b) {
                     if (a.rss_kb.has_value() != b.rss_kb.has_value()) {
                       return a.rss_kb.has_value();
                     }
                     if (a.rss_kb && b.rss_kb && *a.rss_kb != *b.rss_kb) {
                       return *a.rss_kb > *b.rss_kb;
                     }
                     return a.pid < b.pid;
                   });
}

// ---------------------------------------------------------------------------
// ProcessScanner
// ---------------------------------------------------------------------------

std::vector<ProcessRow> ProcessScanner::scan(double elapsed_s) noexcept {
  std::vector<ProcessRow> rows;
  std::unordered_set<std::uint64_t> seen;

  // Numeric directory names only: /proc also contains files ("self",
  // "uptime") and non-pid directories. Entries that vanish between readdir
  // and the reads below are simply skipped (SPEC §7 — never throw).
  for (const std::string& entry : internal::list_dir(root_.proc)) {
    if (!all_digits(entry)) continue;
    const std::string pid_dir = root_.proc_path(entry);
    if (!internal::path_is_dir(pid_dir)) continue;

    auto stat_text = internal::read_file(pid_dir + "/stat");
    if (!stat_text) continue;  // process exited mid-scan: treat as gone
    const auto stat = parse_proc_stat(*stat_text);
    if (!stat) continue;       // malformed stat line: skip this pid only

    ProcessRow row;
    row.pid = stat->pid;
    row.state = stat->state;
    row.threads = stat->threads;
    row.name = stat->comm;  // fallback display name

    // status: VmRSS / Uid — degrade per-field, never drop the row.
    if (auto status_text = internal::read_file(pid_dir + "/status")) {
      const ProcStatusInfo status = parse_proc_status(*status_text);
      row.rss_kb = status.rss_kb;
      row.uid = status.uid;
    }

    // cmdline: first token wins as display name; empty -> keep comm.
    if (auto cmdline = internal::read_file(pid_dir + "/cmdline")) {
      if (auto first = parse_cmdline_first(*cmdline)) row.name = *first;
    }

    // CPU% from (utime + stime) deltas against the persistent table. A pid
    // whose starttime changed was recycled by the kernel: treat as new, no
    // delta (and no negative/wrapped rate — SPEC §7 semantics).
    const std::uint64_t cur_ticks = stat->utime + stat->stime;
    const auto prev = prev_.find(row.pid);
    if (prev != prev_.end() && prev->second.starttime == stat->starttime &&
        std::isfinite(elapsed_s) && elapsed_s > 0.0 &&
        cur_ticks >= prev->second.ticks) {
      const double hz = clock_ticks_per_second();
      row.cpu_pct =
          static_cast<double>(cur_ticks - prev->second.ticks) / (hz * elapsed_s) *
          100.0;
    }

    prev_[row.pid] = PrevSample{stat->starttime, cur_ticks};
    seen.insert(row.pid);
    rows.push_back(std::move(row));
  }

  // Prune pids that are no longer visible so the table cannot grow unbounded
  // across samples.
  for (auto it = prev_.begin(); it != prev_.end();) {
    if (seen.contains(it->first)) {
      ++it;
    } else {
      it = prev_.erase(it);
    }
  }

  return rows;
}

}  // namespace om
