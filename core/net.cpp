// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Network collector implementation. See net.hpp for the API contract and the
// design rules it follows (SPEC §4.4, §5, §7).

#include "net.hpp"

#include <algorithm>
#include <utility>

#include "internal.hpp"

namespace om {

// ---------------------------------------------------------------------------
// /proc/net/dev parsing
// ---------------------------------------------------------------------------

NetDevSample parse_net_dev(std::string_view text) noexcept {
  NetDevSample out;

  for (const std::string& line : internal::split_lines(text)) {
    // Interface rows look like "  eth0: <16 numeric columns>". The two header
    // lines have no ':' at all and are skipped by the check below; a ':' also
    // terminates the name even on otherwise-garbage rows, which then fail the
    // numeric checks and are skipped individually (SPEC §7).
    const std::size_t colon = line.find(':');
    if (colon == std::string::npos) continue;

    std::string name(internal::trim(std::string_view(line).substr(0, colon)));
    if (name.empty()) continue;

    // Defensive: the kernel never emits duplicate names; keep the first.
    bool duplicate = false;
    for (const NetIfaceEntry& e : out.ifaces) {
      if (e.name == name) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) continue;

    std::string_view rest(line);
    rest.remove_prefix(colon + 1);
    const std::vector<std::string> toks = internal::split_ws(rest);

    // rx_bytes and rx_packets are the essential fields; a row without two
    // leading numeric tokens is junk and gets dropped.
    if (toks.size() < 2) continue;
    const auto rx_bytes = internal::parse_u64(toks[0]);
    const auto rx_packets = internal::parse_u64(toks[1]);
    if (!rx_bytes || !rx_packets) continue;

    NetIfaceCounters c;
    c.rx_bytes = *rx_bytes;
    c.rx_packets = *rx_packets;

    // Positional fill of the remaining 14 columns (rx errs/drops/fifo/frame/
    // compressed/multicast, then the tx eight). The first non-numeric or
    // absent token ends the list and the rest stay zero — the same degradation
    // as the trailing jiffy fields in cpu.cpp.
    std::uint64_t* cols[14] = {
        &c.rx_errors,      &c.rx_drops,     &c.rx_fifo,       &c.rx_frames,
        &c.rx_compressed,  &c.rx_multicast, &c.tx_bytes,      &c.tx_packets,
        &c.tx_errors,      &c.tx_drops,     &c.tx_fifo,       &c.tx_frames,
        &c.tx_multicast,   &c.tx_compressed};
    for (std::size_t i = 2; i < toks.size() && (i - 2) < 14; ++i) {
      const auto v = internal::parse_u64(toks[i]);
      if (!v) break;
      *cols[i - 2] = *v;
    }

    out.ifaces.push_back(NetIfaceEntry{std::move(name), c});
  }

  out.ok = !out.ifaces.empty();
  return out;
}

bool is_loopback_iface(std::string_view name) noexcept {
  // Kernel naming is case-sensitive and the loopback iface is exactly "lo".
  return name == "lo";
}

NetDevSample read_net_dev(const ProcfsRoot& root, bool include_loopback) noexcept {
  const auto text = internal::read_file(root.proc_path("net/dev"));
  if (!text) return NetDevSample{};  // missing/unreadable => ok == false

  NetDevSample out = parse_net_dev(*text);
  if (!include_loopback) {
    std::erase_if(out.ifaces, [](const NetIfaceEntry& e) {
      return is_loopback_iface(e.name);
    });
  }
  return out;
}

// ---------------------------------------------------------------------------
// Delta engine
// ---------------------------------------------------------------------------

NetUsage NetDeltaEngine::update(const NetDevSample& cur, double elapsed_s) {
  NetUsage usage;
  usage.ifaces.reserve(cur.ifaces.size());

  const NetDevSample* prev = prev_ ? &*prev_ : nullptr;

  for (const NetIfaceEntry& c : cur.ifaces) {
    NetIfaceRates r;
    r.name = c.name;

    // Match the previous sample by name. An interface that is new (or that
    // reappeared after a reset) has no baseline: its rates stay nullopt
    // ("unavailable") for this tick, exactly like CpuDeltaEngine's handling
    // of hotplugged cores.
    const NetIfaceEntry* p = nullptr;
    if (prev) {
      for (const NetIfaceEntry& pe : prev->ifaces) {
        if (pe.name == c.name) {
          p = &pe;
          break;
        }
      }
    }

    if (p) {
      // counter_rate() covers zero/negative/NaN elapsed and counter resets
      // (cur < prev => nullopt), so no extra guards are needed here.
      r.rx_bytes_per_s =
          counter_rate(p->counters.rx_bytes, c.counters.rx_bytes, elapsed_s);
      r.tx_bytes_per_s =
          counter_rate(p->counters.tx_bytes, c.counters.tx_bytes, elapsed_s);
      r.rx_packets_per_s =
          counter_rate(p->counters.rx_packets, c.counters.rx_packets, elapsed_s);
      r.tx_packets_per_s =
          counter_rate(p->counters.tx_packets, c.counters.tx_packets, elapsed_s);
    }

    usage.ifaces.push_back(std::move(r));
  }

  prev_ = cur;
  return usage;
}

void NetDeltaEngine::reset() noexcept { prev_.reset(); }

// ---------------------------------------------------------------------------
// /proc/net/tcp established count
// ---------------------------------------------------------------------------

std::optional<std::uint64_t> parse_net_tcp_established(std::string_view text) noexcept {
  // Row layout: "sl local_address rem_address st tx_queue rx_queue ...".
  // The state is the 4th whitespace token; "01" is TCP_ESTABLISHED. The
  // header row's 4th token is "st", so it never matches and needs no special
  // case. Rows with fewer than 4 tokens are skipped (SPEC §7: per-row
  // degradation, never an error).
  std::uint64_t count = 0;
  for (const std::string& line : internal::split_lines(text)) {
    const std::vector<std::string> toks = internal::split_ws(line);
    if (toks.size() < 4) continue;
    if (toks[3] == "01") ++count;
  }
  return count;
}

std::optional<std::uint64_t> read_net_tcp_established(const ProcfsRoot& root) noexcept {
  const auto text = internal::read_file(root.proc_path("net/tcp"));
  if (!text) return std::nullopt;  // missing/unreadable => unavailable
  return parse_net_tcp_established(*text);
}

}  // namespace om