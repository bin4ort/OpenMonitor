// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Network collector: per-interface counters/rates from /proc/net/dev and the
// established-connection count from /proc/net/tcp (SPEC §5, §7).
//
// Same design rules as om_core.hpp:
//   * injectable procfs root (SPEC §4.4) — tests point it at fixture dirs;
//   * error/optional semantics everywhere; nothing here ever throws on
//     missing, truncated or malformed input (SPEC §7);
//   * deltas via om::counter_rate (the same primitive the CPU engine uses),
//     held per interface by name — interfaces that appear or disappear simply
//     lose their baseline and report "unavailable" rates until the next tick.
//
// Loopback (`lo`) is excluded from read_net_dev() by default (SPEC §5/§6:
// "lo hidden by default", settings toggle "loopback visibility"); pass
// include_loopback=true or use is_loopback_iface() to render it yourself.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "om_core.hpp"  // om::ProcfsRoot, om::counter_rate

namespace om {

// ---------------------------------------------------------------------------
// /proc/net/dev — one record per interface row (16 positional counters).
//
// Kernel column order is fixed:
//   rx: bytes packets errs drop fifo frame         compressed multicast
//   tx: bytes packets errs drop fifo colls carrier compressed
// Field names follow the SPEC/task vocabulary. Two slots keep kernel names
// instead: the tx "frames" slot is the kernel's `colls` (collisions) counter
// and the tx "multicast" slot is the kernel's `carrier` counter — same
// positions, different kernel-side names.
// ---------------------------------------------------------------------------
struct NetIfaceCounters {
  // Receive side.
  std::uint64_t rx_bytes = 0;
  std::uint64_t rx_packets = 0;
  std::uint64_t rx_errors = 0;
  std::uint64_t rx_drops = 0;
  std::uint64_t rx_fifo = 0;
  std::uint64_t rx_frames = 0;     // kernel rx "frame" errors
  std::uint64_t rx_compressed = 0;
  std::uint64_t rx_multicast = 0;
  // Transmit side.
  std::uint64_t tx_bytes = 0;
  std::uint64_t tx_packets = 0;
  std::uint64_t tx_errors = 0;
  std::uint64_t tx_drops = 0;
  std::uint64_t tx_fifo = 0;
  std::uint64_t tx_frames = 0;     // kernel tx "colls" (collisions)
  std::uint64_t tx_multicast = 0;  // kernel tx "carrier" column
  std::uint64_t tx_compressed = 0;
};

struct NetIfaceEntry {
  std::string name;
  NetIfaceCounters counters;
};

struct NetDevSample {
  // true once at least one usable interface row was parsed. An empty or
  // garbage file yields ok == false with no entries (never an exception).
  bool ok = false;
  std::vector<NetIfaceEntry> ifaces;
};

// Parse the text of /proc/net/dev. The two header lines (no ':' in the iface
// name position) and any row whose leading tokens are not numeric are skipped
// individually; the remaining rows still parse (per-line degradation, SPEC
// §7). Rows with fewer than the full 16 columns keep the columns they have
// and default the missing trailing ones to zero — same degradation as the
// trailing jiffy fields in cpu.cpp. Duplicate interface names keep the first
// occurrence (the kernel never emits duplicates; this is defensive).
NetDevSample parse_net_dev(std::string_view text) noexcept;

// The loopback interface name ("lo"). Exposed so the UI can implement the
// loopback-visibility toggle without re-deriving the convention.
bool is_loopback_iface(std::string_view name) noexcept;

// Read and parse <proc>/net/dev. Loopback rows are dropped unless
// include_loopback is true. A missing/unreadable node yields ok == false.
NetDevSample read_net_dev(const ProcfsRoot& root,
                          bool include_loopback = false) noexcept;

// ---------------------------------------------------------------------------
// Per-interface rates between two samples, matched by interface name.
// nullopt == "unavailable" (first tick, interface appeared/disappeared
// between samples, counter reset, or non-positive/NaN elapsed time) — the
// UI hides or dashes those, it never guesses (SPEC §7).
// ---------------------------------------------------------------------------
struct NetIfaceRates {
  std::string name;
  std::optional<double> rx_bytes_per_s;
  std::optional<double> tx_bytes_per_s;
  std::optional<double> rx_packets_per_s;
  std::optional<double> tx_packets_per_s;
};

struct NetUsage {
  // One entry per interface of the *current* sample, in its order.
  // Interfaces present only in the previous sample are simply absent.
  std::vector<NetIfaceRates> ifaces;
};

// Stateful delta engine for the NET tab, mirroring CpuDeltaEngine: call
// update() once per sampler tick with the latest sample; the first call has
// no baseline and reports unavailable rates. Single-threaded use, like the
// rest of the engine.
class NetDeltaEngine {
 public:
  // Consume `cur`, return rates vs. the previous sample (if any), and make
  // `cur` the new baseline.
  NetUsage update(const NetDevSample& cur, double elapsed_s);

  // Drop the baseline (e.g. on refresh-interval change); the next update
  // behaves like a first tick.
  void reset() noexcept;

  [[nodiscard]] bool has_previous() const noexcept { return prev_.has_value(); }

 private:
  std::optional<NetDevSample> prev_;
};

// ---------------------------------------------------------------------------
// /proc/net/tcp — established (TCP_ESTABLISHED, state "01") connection count.
//
// Best-effort per SPEC §7: v1 reads the IPv4 table only (/proc/net/tcp);
// /proc/net/tcp6 is out of scope. The 4th whitespace token of each row is
// the state; rows with fewer tokens are skipped, and the header row's state
// column reads "st" so it never matches.
// ---------------------------------------------------------------------------

// Count state-01 rows in the text of /proc/net/tcp. Always returns a count
// (0 for a readable table with no established connections or with garbage
// rows); use the reader below to distinguish "table missing" (nullopt).
std::optional<std::uint64_t> parse_net_tcp_established(std::string_view text) noexcept;

// Read <proc>/net/tcp and count established connections. nullopt when the
// node is missing or unreadable.
std::optional<std::uint64_t> read_net_tcp_established(const ProcfsRoot& root) noexcept;

}  // namespace om