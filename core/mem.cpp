// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Memory collectors: /proc/meminfo, /proc/vmstat, /proc/swaps, /proc/uptime.
// SPEC §7 is the authoritative source list; `used = MemTotal - MemAvailable`
// is the §7 convention. Missing nodes degrade to nullopt/empty, never throw.

#include "om_core.hpp"

#include <algorithm>

#include "internal.hpp"

namespace om {

namespace {

using internal::parse_i64;
using internal::parse_u64;
using internal::split_lines;
using internal::split_ws;
using internal::trim;

}  // namespace

// ---------------------------------------------------------------------------
// /proc/meminfo — "Key:  <value> kB" lines.
// ---------------------------------------------------------------------------

MemInfo parse_meminfo(std::string_view text) noexcept {
  MemInfo out;
  for (const std::string& line : split_lines(text)) {
    const std::size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    // View into `line` (alive for the whole iteration) — no copy needed;
    // the key is only compared against string literals below.
    const std::string_view key = trim(std::string_view(line).substr(0, colon));
    std::string_view rest(line);
    rest.remove_prefix(colon + 1);
    auto toks = split_ws(rest);
    if (toks.empty()) continue;
    auto val = parse_u64(toks[0]);
    if (!val) continue;  // garbage value: treat the key as absent

    if (key == "MemTotal") out.mem_total_kb = *val;
    else if (key == "MemFree") out.mem_free_kb = *val;
    else if (key == "MemAvailable") out.mem_available_kb = *val;
    else if (key == "Buffers") out.buffers_kb = *val;
    else if (key == "Cached") out.cached_kb = *val;
    else if (key == "SReclaimable") out.sreclaimable_kb = *val;
    else if (key == "Shmem") out.shmem_kb = *val;
    else if (key == "Committed_AS") out.committed_as_kb = *val;
    else if (key == "SwapTotal") out.swap_total_kb = *val;
    else if (key == "SwapFree") out.swap_free_kb = *val;
    // All other meminfo keys are ignored for v1.
  }
  out.ok = out.mem_total_kb.has_value() || out.mem_free_kb.has_value() ||
           out.mem_available_kb.has_value();
  return out;
}

MemInfo read_meminfo(const ProcfsRoot& root) noexcept {
  auto text = internal::read_file(root.proc_path("meminfo"));
  if (!text) return MemInfo{};  // ok=false
  return parse_meminfo(*text);
}

// ---------------------------------------------------------------------------
// /proc/vmstat — "<key> <value>" lines (detail view: pgpgin/pgpgout etc.).
// ---------------------------------------------------------------------------

VmStat parse_vmstat(std::string_view text) noexcept {
  VmStat out;
  bool any = false;
  for (const std::string& line : split_lines(text)) {
    auto toks = split_ws(line);
    if (toks.size() < 2) continue;
    auto val = parse_u64(toks[1]);
    if (!val) continue;
    const std::string& key = toks[0];
    if (key == "pgpgin") {
      out.pgpgin = *val;
      any = true;
    } else if (key == "pgpgout") {
      out.pgpgout = *val;
      any = true;
    } else if (key == "pswpin") {
      out.pswpin = *val;
      any = true;
    } else if (key == "pswpout") {
      out.pswpout = *val;
      any = true;
    } else if (key == "pgfault") {
      out.pgfault = *val;
      any = true;
    } else if (key == "pgmajfault") {
      out.pgmajfault = *val;
      any = true;
    }
  }
  out.ok = any;
  return out;
}

VmStat read_vmstat(const ProcfsRoot& root) noexcept {
  auto text = internal::read_file(root.proc_path("vmstat"));
  if (!text) return VmStat{};
  return parse_vmstat(*text);
}

// ---------------------------------------------------------------------------
// /proc/swaps — header line + one row per swap device:
//   Filename  Type  Size  Used  Priority   (sizes in kB)
// ---------------------------------------------------------------------------

std::vector<SwapEntry> parse_swaps(std::string_view text) noexcept {
  std::vector<SwapEntry> out;
  bool first = true;
  for (const std::string& line : split_lines(text)) {
    if (first) {
      first = false;
      // Standard header is "Filename Type Size Used Priority"; skip it only
      // when it actually looks like one, so a headerless kernel variant still
      // yields its data rows.
      if (line.compare(0, 8, "Filename") == 0) continue;
    }
    auto toks = split_ws(line);
    if (toks.size() < 5) continue;  // malformed row: skip, keep parsing others
    // Size is the essential field; a row whose Size is not numeric is junk
    // (e.g. a truncated/garbled line) and gets skipped. Used/Priority stay
    // optional so field-level variance degrades instead of dropping the
    // whole device (SPEC §7).
    auto size = parse_u64(toks[2]);
    if (!size) continue;
    SwapEntry e;
    e.filename = toks[0];
    e.type = toks[1];
    e.size_kb = *size;
    e.used_kb = parse_u64(toks[3]);
    if (auto p = parse_i64(toks[4])) e.priority = static_cast<int>(*p);
    out.push_back(std::move(e));
  }
  return out;
}

std::vector<SwapEntry> read_swaps(const ProcfsRoot& root) noexcept {
  auto text = internal::read_file(root.proc_path("swaps"));
  if (!text) return {};
  return parse_swaps(*text);
}

// ---------------------------------------------------------------------------
// /proc/uptime — "<uptime_s> <idle_s>"; we only need the first field.
// ---------------------------------------------------------------------------

std::optional<double> parse_uptime(std::string_view text) noexcept {
  auto toks = split_ws(text);
  if (toks.empty()) return std::nullopt;
  return internal::parse_double(toks[0]);
}

std::optional<double> read_uptime(const ProcfsRoot& root) noexcept {
  auto text = internal::read_file(root.proc_path("uptime"));
  if (!text) return std::nullopt;
  return parse_uptime(*text);
}

}  // namespace om