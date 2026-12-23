// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// NET TrafficStats JNI bridge tests (app/jni_net.*), issue #2:
//   1. The JNI glue's HOST-SIDE degradation: on the host the readers report
//      unavailable (nullopt / empty) and the JavaVM setter is inert — no
//      crash, ever (SPEC §7), so host builds and the suite stay green.
//   2. The delta->rate math the Android path runs through
//      (NetTrafficRateBetween / NetIfaceTrafficRateBetween): first-tick
//      baseline semantics, exact B/s values, counter reset, degenerate
//      elapsed (0 / negative / NaN), independent sides, name matching —
//      the exact semantics om::counter_rate implements for the procfs
//      engines, verified here on the platform-independent helpers.
//
// The JNI calls themselves run on-device only (verified by the app shell's
// on-device check — logcat one-shots carry the probe evidence); this suite
// covers everything that is host-observable.
//
// BUILD NOTE: like tests/test_core_data_source.cpp, the implementation under
// test is pulled in textually — the host test target links om_core + om_ui
// only (CMakeLists are frozen by the workstream rules), and app/jni_net.cpp
// compiles to its degradation stubs on the host (the JNI half is behind
// __ANDROID__). No CMake change is required or allowed: tests/*.cpp is
// globbed.

#include <doctest/doctest.h>

#include "app/jni_net.cpp"  // host degradation stubs + the pure delta math

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace {

om::app::NetTrafficTotals Totals(std::optional<std::uint64_t> rx,
                                 std::optional<std::uint64_t> tx) {
  return om::app::NetTrafficTotals{rx, tx};
}

om::app::NetIfaceTraffic Iface(std::string name,
                               std::optional<std::uint64_t> rx,
                               std::optional<std::uint64_t> tx) {
  return om::app::NetIfaceTraffic{std::move(name), rx, tx};
}

} // namespace

TEST_SUITE("net trafficstats (jni bridge)") {

// ---------------------------------------------------------------------------
// Host-side degradation of the JNI glue (SPEC §7: never crash, never
// fabricate). On the host there is no JVM: the readers must report
// unavailable and the setter must be inert — including with a garbage
// pointer (a host build can never dereference it as a JavaVM).
// ---------------------------------------------------------------------------
TEST_CASE("host degradation: readers report unavailable, setter is inert") {
  // Repeated reads (the lazy-init paths would run on-device) stay
  // unavailable and never crash.
  for (int i = 0; i < 3; ++i) {
    const om::app::NetTrafficTotals t = om::app::ReadNetTrafficTotals();
    CHECK_FALSE(t.rx_bytes.has_value());
    CHECK_FALSE(t.tx_bytes.has_value());
  }
  CHECK(om::app::ReadNetIfaceTraffic().empty());

  // Null and garbage JavaVM pointers are both inert on the host.
  om::app::SetNetTrafficJavaVM(nullptr);
  om::app::SetNetTrafficJavaVM(reinterpret_cast<void*>(0x1234));

  // Still unavailable afterwards — the setter changed nothing observable.
  const om::app::NetTrafficTotals t = om::app::ReadNetTrafficTotals();
  CHECK_FALSE(t.rx_bytes.has_value());
  CHECK_FALSE(t.tx_bytes.has_value());
  CHECK(om::app::ReadNetIfaceTraffic().empty());
}

// ---------------------------------------------------------------------------
// Device-wide delta math (the aggregate history source on Android).
// ---------------------------------------------------------------------------
TEST_CASE("device-wide rates: first tick has no baseline -> unavailable") {
  const om::app::NetTrafficRates r =
      om::app::NetTrafficRateBetween(std::nullopt, Totals(1000, 2000), 1.0);
  CHECK_FALSE(r.rx_bytes_per_s.has_value());
  CHECK_FALSE(r.tx_bytes_per_s.has_value());
}

TEST_CASE("device-wide rates: two ticks -> exact B/s, baseline advances") {
  const auto prev = Totals(1000, 500);
  const auto cur = Totals(1000 + 4096, 500 + 10240);
  const om::app::NetTrafficRates r =
      om::app::NetTrafficRateBetween(prev, cur, 2.0);
  REQUIRE(r.rx_bytes_per_s.has_value());
  REQUIRE(r.tx_bytes_per_s.has_value());
  CHECK(*r.rx_bytes_per_s == doctest::Approx(2048.0)); // 4096 B / 2 s
  CHECK(*r.tx_bytes_per_s == doctest::Approx(5120.0)); // 10240 B / 2 s

  // The baseline advanced: a quiet next tick yields 0 B/s, not nullopt.
  const auto quiet = Totals(cur.rx_bytes, cur.tx_bytes);
  const om::app::NetTrafficRates r2 =
      om::app::NetTrafficRateBetween(cur, quiet, 1.0);
  REQUIRE(r2.rx_bytes_per_s.has_value());
  CHECK(*r2.rx_bytes_per_s == doctest::Approx(0.0));
}

TEST_CASE("device-wide rates: counter reset -> unavailable (never negative)") {
  // A reboot/counter reset (cur < prev) must yield nullopt — the same
  // guard om::counter_rate applies to the procfs engines.
  const om::app::NetTrafficRates r =
      om::app::NetTrafficRateBetween(Totals(5000, 5000), Totals(100, 100), 1.0);
  CHECK_FALSE(r.rx_bytes_per_s.has_value());
  CHECK_FALSE(r.tx_bytes_per_s.has_value());
}

TEST_CASE("device-wide rates: degenerate elapsed -> unavailable") {
  const auto prev = Totals(0, 0);
  const auto cur = Totals(1024, 2048);
  // Zero, negative and NaN elapsed all degrade (counter_rate's guard).
  for (double elapsed : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN()}) {
    const om::app::NetTrafficRates r =
        om::app::NetTrafficRateBetween(prev, cur, elapsed);
    CHECK_FALSE(r.rx_bytes_per_s.has_value());
    CHECK_FALSE(r.tx_bytes_per_s.has_value());
  }
}

TEST_CASE("device-wide rates: sides are independent") {
  // One side missing on either sample only blanks that side.
  const om::app::NetTrafficRates r1 = om::app::NetTrafficRateBetween(
      Totals(std::nullopt, 0), Totals(1024, 2048), 1.0);
  CHECK_FALSE(r1.rx_bytes_per_s.has_value());
  REQUIRE(r1.tx_bytes_per_s.has_value());
  CHECK(*r1.tx_bytes_per_s == doctest::Approx(2048.0));

  const om::app::NetTrafficRates r2 = om::app::NetTrafficRateBetween(
      Totals(0, 0), Totals(4096, std::nullopt), 1.0);
  REQUIRE(r2.rx_bytes_per_s.has_value());
  CHECK(*r2.rx_bytes_per_s == doctest::Approx(4096.0));
  CHECK_FALSE(r2.tx_bytes_per_s.has_value());
}

// ---------------------------------------------------------------------------
// Per-interface delta math (best-effort API 31+ rows).
// ---------------------------------------------------------------------------
TEST_CASE("iface rates: first sight -> unavailable, name preserved") {
  const om::app::NetIfaceTrafficRates r =
      om::app::NetIfaceTrafficRateBetween(std::nullopt, Iface("wlan0", 100, 200),
                                          1.0);
  CHECK(r.name == "wlan0");
  CHECK_FALSE(r.rx_bytes_per_s.has_value());
  CHECK_FALSE(r.tx_bytes_per_s.has_value());
}

TEST_CASE("iface rates: name match -> exact B/s; mismatch -> unavailable") {
  const auto prev = Iface("wlan0", 100, 200);
  const om::app::NetIfaceTrafficRates r =
      om::app::NetIfaceTrafficRateBetween(prev, Iface("wlan0", 600, 700), 1.0);
  CHECK(r.name == "wlan0");
  REQUIRE(r.rx_bytes_per_s.has_value());
  REQUIRE(r.tx_bytes_per_s.has_value());
  CHECK(*r.rx_bytes_per_s == doctest::Approx(500.0));
  CHECK(*r.tx_bytes_per_s == doctest::Approx(500.0));

  // A different name (interface swapped between ticks) has no baseline:
  // unavailable rates, exactly like a re-appeared procfs interface.
  const om::app::NetIfaceTrafficRates r2 =
      om::app::NetIfaceTrafficRateBetween(prev, Iface("rmnet_data0", 900, 950),
                                          1.0);
  CHECK(r2.name == "rmnet_data0");
  CHECK_FALSE(r2.rx_bytes_per_s.has_value());
  CHECK_FALSE(r2.tx_bytes_per_s.has_value());
}

TEST_CASE("iface rates: half-read entry -> that side unavailable only") {
  // The bridge keeps entries whose reads failed on one side (nullopt); the
  // rate math must blank exactly that side and keep the other.
  const auto prev = Iface("wlan0", 1000, 2000);
  const om::app::NetIfaceTrafficRates r = om::app::NetIfaceTrafficRateBetween(
      prev, Iface("wlan0", 3000, std::nullopt), 1.0);
  REQUIRE(r.rx_bytes_per_s.has_value());
  CHECK(*r.rx_bytes_per_s == doctest::Approx(2000.0));
  CHECK_FALSE(r.tx_bytes_per_s.has_value());
}

// ---------------------------------------------------------------------------
// Ring semantics: the exact sequence MapNetTrafficStats pushes into the
// aggregate history (frozen NetRxHistory/NetTxHistory contract): -1 until
// the second consecutive sample, then real B/s. The NET tab renders -1 as
// "-" and sanitizes history graphs around it (never a fabricated point).
// ---------------------------------------------------------------------------
TEST_CASE("ring semantics: -1 first tick, real rate from the second on") {
  std::optional<om::app::NetTrafficTotals> prev;
  std::vector<float> rx_ring;

  // Tick 1: no baseline (and elapsed 0 on the very first cycle, as Run()
  // drives it) -> unavailable -> the ring gets the -1 sentinel.
  const auto s1 = Totals(1000, 2000);
  auto r1 = om::app::NetTrafficRateBetween(prev, s1, 0.0);
  prev = s1;
  CHECK_FALSE(r1.rx_bytes_per_s.has_value());
  rx_ring.push_back(r1.rx_bytes_per_s.has_value()
                        ? static_cast<float>(*r1.rx_bytes_per_s)
                        : -1.0f);

  // Tick 2: baseline exists -> real rate.
  const auto s2 = Totals(1500, 2400);
  auto r2 = om::app::NetTrafficRateBetween(prev, s2, 1.0);
  prev = s2;
  REQUIRE(r2.rx_bytes_per_s.has_value());
  CHECK(*r2.rx_bytes_per_s == doctest::Approx(500.0));
  CHECK(*r2.tx_bytes_per_s == doctest::Approx(400.0));
  rx_ring.push_back(static_cast<float>(*r2.rx_bytes_per_s));

  REQUIRE(rx_ring.size() == 2);
  CHECK(rx_ring[0] == doctest::Approx(-1.0f)); // sentinel: UI renders "-"
  CHECK(rx_ring[1] == doctest::Approx(500.0)); // real B/s
}

} // TEST_SUITE("net trafficstats (jni bridge)")