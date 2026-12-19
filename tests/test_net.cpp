// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Network collector tests (core/net.hpp): /proc/net/dev parsing + loopback
// exclusion, the per-interface delta engine, and the /proc/net/tcp
// established count. Mirrors test_cpu.cpp: real fixtures for the happy path,
// synthetic fixtures and in-code samples for the edge cases (SPEC §7:
// missing/garbage input degrades to "unavailable", never throws).

#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "core/net.hpp"
#include "core/om_core.hpp"
#include "test_util.hpp"

TEST_SUITE("net_dev parsing") {

TEST_CASE("real capture: both interfaces parse with correct column order") {
  const om::NetDevSample s = om::parse_net_dev(testutil::require_fixture("real/net/dev"));
  REQUIRE(s.ok);
  REQUIRE(s.ifaces.size() == 2);

  // Fixture was captured with the host iface renamed to a generic name.
  REQUIRE(s.ifaces[0].name == "lo");
  REQUIRE(s.ifaces[1].name == "eth0");

  // lo: symmetric rx/tx, everything else zero.
  const om::NetIfaceCounters& lo = s.ifaces[0].counters;
  CHECK(lo.rx_bytes == 188685691);
  CHECK(lo.rx_packets == 669909);
  CHECK(lo.tx_bytes == 188685691);
  CHECK(lo.tx_packets == 669909);
  CHECK(lo.rx_errors == 0);
  CHECK(lo.rx_drops == 0);
  CHECK(lo.tx_errors == 0);
  CHECK(lo.tx_drops == 0);
  CHECK(lo.rx_multicast == 0);
  CHECK(lo.tx_compressed == 0);

  // eth0: non-zero values at the positional slots prove the column mapping
  // (rx_drops is column 3, rx_multicast column 7, tx_bytes column 8, ...).
  const om::NetIfaceCounters& eth = s.ifaces[1].counters;
  CHECK(eth.rx_bytes == 12103795816);
  CHECK(eth.rx_packets == 9468679);
  CHECK(eth.rx_errors == 0);
  CHECK(eth.rx_drops == 16645);
  CHECK(eth.rx_fifo == 0);
  CHECK(eth.rx_frames == 0);
  CHECK(eth.rx_compressed == 0);
  CHECK(eth.rx_multicast == 6573);
  CHECK(eth.tx_bytes == 845071128);
  CHECK(eth.tx_packets == 2737370);
  CHECK(eth.tx_errors == 0);
  CHECK(eth.tx_drops == 0);
  CHECK(eth.tx_frames == 0);
  CHECK(eth.tx_multicast == 0);
  CHECK(eth.tx_compressed == 0);
}

TEST_CASE("empty file: not ok, no entries, no throw") {
  const om::NetDevSample s =
      om::parse_net_dev(testutil::require_fixture("synth/proc/net/dev_empty"));
  CHECK_FALSE(s.ok);
  CHECK(s.ifaces.empty());
}

TEST_CASE("garbage file: not ok, no entries, no throw") {
  const om::NetDevSample s =
      om::parse_net_dev(testutil::require_fixture("synth/proc/net/dev_garbage"));
  CHECK_FALSE(s.ok);
  CHECK(s.ifaces.empty());
}

TEST_CASE("header-only input parses to nothing usable") {
  static const char* kHeaders =
      "Inter-|   Receive                                                |  Transmit\n"
      " face |bytes    packets errs drop fifo frame compressed multicast|bytes"
      "    packets errs drop fifo colls carrier compressed\n";
  const om::NetDevSample s = om::parse_net_dev(kHeaders);
  CHECK_FALSE(s.ok);
  CHECK(s.ifaces.empty());
}

TEST_CASE("missing columns / mid-row garbage / duplicates degrade per row") {
  const om::NetDevSample s =
      om::parse_net_dev(testutil::require_fixture("synth/proc/net/dev_partial"));

  // Two usable rows survive: the 2-column eth0 row and the garbage-tainted
  // wlan0 row. The duplicate-name and the u64-overflow rows are dropped.
  REQUIRE(s.ok);
  REQUIRE(s.ifaces.size() == 2);

  REQUIRE(s.ifaces[0].name == "eth0");
  CHECK(s.ifaces[0].counters.rx_bytes == 1234);
  CHECK(s.ifaces[0].counters.rx_packets == 56);
  // Missing trailing columns default to zero (cpu.cpp precedent).
  CHECK(s.ifaces[0].counters.rx_errors == 0);
  CHECK(s.ifaces[0].counters.tx_bytes == 0);
  CHECK(s.ifaces[0].counters.tx_compressed == 0);

  REQUIRE(s.ifaces[1].name == "wlan0");
  CHECK(s.ifaces[1].counters.rx_bytes == 10);
  CHECK(s.ifaces[1].counters.rx_packets == 20);
  // First non-numeric token ends the column list; the rest stay zero.
  CHECK(s.ifaces[1].counters.rx_errors == 0);
  CHECK(s.ifaces[1].counters.tx_bytes == 0);
}

TEST_CASE("missing node: reader reports unavailable, never throws") {
  // synth_root() has no net/dev node.
  const om::NetDevSample s = om::read_net_dev(testutil::synth_root());
  CHECK_FALSE(s.ok);
  CHECK(s.ifaces.empty());
}

}  // namespace net_dev parsing

TEST_SUITE("net loopback exclusion") {

TEST_CASE("lo is hidden by default in the reader") {
  const om::NetDevSample s = om::read_net_dev(testutil::real_root());
  REQUIRE(s.ok);
  REQUIRE(s.ifaces.size() == 1);
  CHECK(s.ifaces[0].name == "eth0");
  for (const auto& e : s.ifaces) CHECK_FALSE(om::is_loopback_iface(e.name));
}

TEST_CASE("lo can be included on demand (settings: loopback visibility)") {
  const om::NetDevSample s = om::read_net_dev(testutil::real_root(), true);
  REQUIRE(s.ok);
  REQUIRE(s.ifaces.size() == 2);
  CHECK(s.ifaces[0].name == "lo");
  CHECK(s.ifaces[1].name == "eth0");
}

TEST_CASE("is_loopback_iface matches exactly the kernel loopback name") {
  CHECK(om::is_loopback_iface("lo"));
  CHECK_FALSE(om::is_loopback_iface("eth0"));
  CHECK_FALSE(om::is_loopback_iface("wlan0"));
  CHECK_FALSE(om::is_loopback_iface("lo:"));
  CHECK_FALSE(om::is_loopback_iface("Lo"));  // kernel names are case-sensitive
  CHECK_FALSE(om::is_loopback_iface(""));
}

}  // namespace net loopback exclusion

TEST_SUITE("net delta engine") {

// Helper: parse a synth fixture into a sample (fails loudly if missing).
static om::NetDevSample sample_from(std::string_view rel) {
  return om::parse_net_dev(testutil::require_fixture(rel));
}

// Find an entry by name; fails the test if absent.
static const om::NetIfaceRates& rates_for(const om::NetUsage& u,
                                          std::string_view name) {
  for (const auto& r : u.ifaces) {
    if (r.name == name) return r;
  }
  FAIL("interface '" << name << "' missing from usage");
  return u.ifaces.at(0);
}

TEST_CASE("first tick: no baseline, all rates unavailable") {
  om::NetDeltaEngine eng;
  CHECK_FALSE(eng.has_previous());

  const om::NetUsage u = eng.update(sample_from("synth/proc/net/dev_a"), 1.0);

  CHECK(eng.has_previous());
  REQUIRE(u.ifaces.size() == 3);  // lo, eth0, wlan0
  for (const auto& r : u.ifaces) {
    CHECK_FALSE(r.rx_bytes_per_s.has_value());
    CHECK_FALSE(r.tx_bytes_per_s.has_value());
    CHECK_FALSE(r.rx_packets_per_s.has_value());
    CHECK_FALSE(r.tx_packets_per_s.has_value());
  }
}

TEST_CASE("two ticks: per-interface rates match the fixture deltas") {
  om::NetDeltaEngine eng;
  eng.update(sample_from("synth/proc/net/dev_a"), 1.0);
  const om::NetUsage u = eng.update(sample_from("synth/proc/net/dev_b"), 2.0);

  // eth0: rx 5000->9000, tx 50000->70000, rx pkts 50->150, tx pkts 500->1000
  // over 2.0 s.
  const om::NetIfaceRates& eth = rates_for(u, "eth0");
  REQUIRE(eth.rx_bytes_per_s.has_value());
  REQUIRE(eth.tx_bytes_per_s.has_value());
  REQUIRE(eth.rx_packets_per_s.has_value());
  REQUIRE(eth.tx_packets_per_s.has_value());
  CHECK(*eth.rx_bytes_per_s == doctest::Approx(2000.0));
  CHECK(*eth.tx_bytes_per_s == doctest::Approx(10000.0));
  CHECK(*eth.rx_packets_per_s == doctest::Approx(50.0));
  CHECK(*eth.tx_packets_per_s == doctest::Approx(250.0));

  // lo: flat counters => exactly 0/s, still available.
  const om::NetIfaceRates& lo = rates_for(u, "lo");
  REQUIRE(lo.rx_bytes_per_s.has_value());
  CHECK(*lo.rx_bytes_per_s == doctest::Approx(0.0));
  CHECK(*lo.tx_bytes_per_s == doctest::Approx(0.0));

  // dummy0 appeared in the current sample: no baseline, rates unavailable.
  const om::NetIfaceRates& dummy = rates_for(u, "dummy0");
  CHECK_FALSE(dummy.rx_bytes_per_s.has_value());
  CHECK_FALSE(dummy.tx_packets_per_s.has_value());
}

TEST_CASE("interface disappearing between samples is simply absent") {
  om::NetDeltaEngine eng;
  eng.update(sample_from("synth/proc/net/dev_a"), 1.0);  // has wlan0
  const om::NetUsage u = eng.update(sample_from("synth/proc/net/dev_b"), 1.0);

  bool saw_wlan = false;
  for (const auto& r : u.ifaces) {
    if (r.name == "wlan0") saw_wlan = true;
  }
  CHECK_FALSE(saw_wlan);  // output reflects the *current* sample only
}

TEST_CASE("zero, negative and NaN elapsed: rates unavailable, no throw") {
  for (double elapsed : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN()}) {
    om::NetDeltaEngine eng;
    eng.update(sample_from("synth/proc/net/dev_a"), 1.0);
    const om::NetUsage u = eng.update(sample_from("synth/proc/net/dev_b"), elapsed);
    for (const auto& r : u.ifaces) {
      if (r.name == "dummy0") continue;  // new iface: unavailable anyway
      CHECK_FALSE(r.rx_bytes_per_s.has_value());
      CHECK_FALSE(r.tx_bytes_per_s.has_value());
      CHECK_FALSE(r.rx_packets_per_s.has_value());
      CHECK_FALSE(r.tx_packets_per_s.has_value());
    }
  }
}

TEST_CASE("counter reset (iface re-created / wrap): unavailable, not negative") {
  // Build the samples in code, like test_cpu.cpp's reset case.
  auto make_sample = [](std::uint64_t rx, std::uint64_t tx) {
    om::NetDevSample s;
    s.ok = true;
    s.ifaces.push_back(om::NetIfaceEntry{"eth0", om::NetIfaceCounters{}});
    s.ifaces[0].counters.rx_bytes = rx;
    s.ifaces[0].counters.tx_bytes = tx;
    return s;
  };

  om::NetDeltaEngine eng;
  eng.update(make_sample(1000, 100), 1.0);
  const om::NetUsage u = eng.update(make_sample(5, 100), 1.0);  // rx went back

  REQUIRE(u.ifaces.size() == 1);
  CHECK_FALSE(u.ifaces[0].rx_bytes_per_s.has_value());  // reset => unavailable
  REQUIRE(u.ifaces[0].tx_bytes_per_s.has_value());      // flat => 0/s
  CHECK(*u.ifaces[0].tx_bytes_per_s == doctest::Approx(0.0));
}

TEST_CASE("reset() drops the baseline; next update behaves like a first tick") {
  om::NetDeltaEngine eng;
  eng.update(sample_from("synth/proc/net/dev_a"), 1.0);
  REQUIRE(eng.has_previous());

  eng.reset();
  CHECK_FALSE(eng.has_previous());

  const om::NetUsage u = eng.update(sample_from("synth/proc/net/dev_b"), 1.0);
  REQUIRE(u.ifaces.size() == 3);
  for (const auto& r : u.ifaces) {
    CHECK_FALSE(r.rx_bytes_per_s.has_value());
    CHECK_FALSE(r.tx_bytes_per_s.has_value());
  }
}

TEST_CASE("real capture fed twice: flat counters yield available 0/s rates") {
  // Same capture twice => every counter unchanged => rate exactly 0 and
  // *available* (0 is a real reading; "unavailable" is nullopt).
  const om::NetDevSample s = om::parse_net_dev(testutil::require_fixture("real/net/dev"));
  REQUIRE(s.ok);

  om::NetDeltaEngine eng;
  eng.update(s, 1.0);
  const om::NetUsage u = eng.update(s, 1.0);

  REQUIRE(u.ifaces.size() == s.ifaces.size());
  for (const auto& r : u.ifaces) {
    REQUIRE(r.rx_bytes_per_s.has_value());
    CHECK(*r.rx_bytes_per_s == doctest::Approx(0.0));
    CHECK(*r.tx_bytes_per_s == doctest::Approx(0.0));
    CHECK(*r.rx_packets_per_s == doctest::Approx(0.0));
    CHECK(*r.tx_packets_per_s == doctest::Approx(0.0));
  }
}

}  // namespace net delta engine

TEST_SUITE("net tcp established") {

TEST_CASE("real capture: established count matches the sanitized fixture") {
  const std::optional<std::uint64_t> n =
      om::read_net_tcp_established(testutil::real_root());
  REQUIRE(n.has_value());
  // 22 state-01 rows in the committed fixture (addresses genericized).
  CHECK(*n == 22);
}

TEST_CASE("synthetic table: counts only state 01 rows") {
  const std::optional<std::uint64_t> n = om::parse_net_tcp_established(
      testutil::require_fixture("synth/proc/net/tcp_established"));
  REQUIRE(n.has_value());
  CHECK(*n == 3);  // three 01 rows; 0A (listen) and 06 (time_wait) ignored
}

TEST_CASE("header-only / empty / garbage tables: zero, but still available") {
  const auto header_only = om::parse_net_tcp_established(
      testutil::require_fixture("synth/proc/net/tcp_header_only"));
  REQUIRE(header_only.has_value());
  CHECK(*header_only == 0);

  const auto empty =
      om::parse_net_tcp_established(testutil::require_fixture("synth/proc/net/tcp_empty"));
  REQUIRE(empty.has_value());
  CHECK(*empty == 0);

  const auto garbage = om::parse_net_tcp_established(
      testutil::require_fixture("synth/proc/net/tcp_garbage"));
  REQUIRE(garbage.has_value());
  CHECK(*garbage == 0);
}

TEST_CASE("missing node: unavailable (nullopt), never throws") {
  // synth_root() has no net/tcp node.
  CHECK_FALSE(om::read_net_tcp_established(testutil::synth_root()).has_value());
}

}  // namespace net tcp established