// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Per-core CPU load from cpuidle residency (core/cpu_idle.{h,cpp}) — three
// halves:
//
// 1. Collector (read_snapshot) against runtime-built sysfs trees (the
//    tests/fixtures/ tree is shared and committed; these trees are built in
//    a temp dir per run, same pattern as test_core_data_source.cpp): state
//    enumeration + numeric ordering, cpuN decoy filtering, whole-core
//    degradation on garbage/partial residency, missing-tree degradation.
//
// 2. Delta engine (IdleDeltaEngine): first-tick semantics, the busy% math
//    (elapsed - idle_delta)/elapsed, and every SPEC §7 sanity rule —
//    counter reset, state-count change, unit mismatch (idle > elapsed),
//    overflow, non-positive/NaN elapsed, hotplug, clamp, reset().
//
// 3. Sampler fallback integration: with no readable /proc/stat cpuN lines
//    (the Android SELinux situation, issue #8) snap.cpu.core_busy_pct comes
//    from cpuidle; with /proc/stat readable the jiffy engine stays the
//    authority (never mixed); reset_delta() resets both engines.

#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/cpu_idle.h"
#include "core/om_core.hpp"

namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------------------
// Temp proc/sys tree: both roots are subdirectories of one temp dir, so a
// test can build exactly the procfs/sysfs layout it needs at runtime.
// ---------------------------------------------------------------------------
class TempTree {
 public:
  explicit TempTree(std::string name)
      : dir_(fs::temp_directory_path() /
             ("om_cpu_idle_" + name + "_" + std::to_string(NextId()))) {
    fs::create_directories(dir_ / "proc");
    fs::create_directories(dir_ / "sys");
  }
  TempTree(const TempTree&) = delete;
  TempTree& operator=(const TempTree&) = delete;
  ~TempTree() {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  om::ProcfsRoot root() const {
    return om::ProcfsRoot((dir_ / "proc").string(), (dir_ / "sys").string());
  }

  void Write(const std::string& rel, std::string_view content) const {
    const fs::path p = dir_ / rel;
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
  }

  void WriteSys(std::string_view rel, std::string_view content) const {
    Write("sys/" + std::string(rel), content);
  }
  void WriteProc(std::string_view rel, std::string_view content) const {
    Write("proc/" + std::string(rel), content);
  }

  // One cpuidle residency node (microseconds), e.g. core 2 state 1.
  void WriteResidency(int core, int state, std::string_view us) const {
    WriteSys("devices/system/cpu/cpu" + std::to_string(core) + "/cpuidle/state" +
                 std::to_string(state) + "/residency",
             us);
  }

 private:
  static std::atomic<unsigned>& Counter() {
    static std::atomic<unsigned> c{0};
    return c;
  }
  static unsigned NextId() { return Counter().fetch_add(1); }

  fs::path dir_;
};

// Build an engine snapshot from (core_id, residency vector) pairs.
om::cpu_idle::Snapshot MakeSnap(
    std::initializer_list<std::pair<int, std::vector<std::uint64_t>>> cores) {
  om::cpu_idle::Snapshot s;
  for (const auto& [id, res] : cores) s.cores.push_back({id, res});
  return s;
}

// /proc/stat text with controlled jiffy values. Field order:
// user nice system idle iowait irq softirq steal guest guest_nice.
constexpr const char* kStatA =
    "cpu  100 0 0 900 0 0 0 0 0 0\n"
    "cpu0 50 0 0 450 0 0 0 0 0 0\n"
    "cpu1 50 0 0 450 0 0 0 0 0 0\n"
    "ctxt 1000\n"
    "intr 5000\n";
// cpu0: total 500 -> 1100 (busy 50 -> 125) => 75/600 = 12.5%
// cpu1: total 500 -> 600  (busy 50 -> 75)  => 25/100  = 25%
constexpr const char* kStatB =
    "cpu  200 0 0 1800 0 0 0 0 0 0\n"
    "cpu0 125 0 0 975 0 0 0 0 0 0\n"
    "cpu1 75 0 0 525 0 0 0 0 0 0\n"
    "ctxt 2000\n"
    "intr 9000\n";

}  // namespace

// ---------------------------------------------------------------------------
// 1. Collector
// ---------------------------------------------------------------------------
TEST_SUITE("cpuidle collector") {

TEST_CASE("main tree: states, numeric ordering, decoys, whole-core degradation") {
  TempTree t("main");
  // cpu0: state0/1/2 plus state10 — state dirs must sort NUMERICALLY, and a
  // non-state entry inside cpuidle/ must be ignored.
  t.WriteResidency(0, 0, "500000\n");
  t.WriteResidency(0, 1, "250000");
  t.WriteResidency(0, 2, "100000");
  t.WriteResidency(0, 10, "7");
  t.WriteSys("devices/system/cpu/cpu0/cpuidle/notes", "vendor junk\n");
  // cpu1: two healthy states.
  t.WriteResidency(1, 0, "900000");
  t.WriteResidency(1, 1, "100000");
  // cpu2: garbage residency node poisons the WHOLE core (a partial sum would
  // understate idle time and fabricate load).
  t.WriteResidency(2, 0, "abc");
  t.WriteResidency(2, 1, "123");
  // cpu3: a real core dir (online node) but NO cpuidle tree -> empty slot.
  t.WriteSys("devices/system/cpu/cpu3/online", "1\n");
  // cpu10: valid, and must sort AFTER cpu3 (numeric, not lexicographic).
  t.WriteResidency(10, 0, "42");
  // Decoys in the cpu dir: the cpufreq policy container, a non-cpu name, a
  // bare "cpu", and an overflowing id.
  t.WriteSys("devices/system/cpu/cpufreq/policy0/scaling_cur_freq", "1800000");
  t.WriteSys("devices/system/cpu/notacpu/whatever", "1");
  t.WriteSys("devices/system/cpu/cpu/whatever", "1");
  t.WriteSys("devices/system/cpu/cpu99999999999999999999999/whatever", "1");

  const om::cpu_idle::Snapshot snap = om::cpu_idle::read_snapshot(t.root());
  REQUIRE(snap.cores.size() == 5);
  // Numeric core ordering.
  CHECK(snap.cores[0].core_id == 0);
  CHECK(snap.cores[1].core_id == 1);
  CHECK(snap.cores[2].core_id == 2);
  CHECK(snap.cores[3].core_id == 3);
  CHECK(snap.cores[4].core_id == 10);
  // cpu0: states in numeric order (state10 last), trailing newline trimmed.
  CHECK(snap.cores[0].residency_us ==
        std::vector<std::uint64_t>{500000, 250000, 100000, 7});
  CHECK(snap.cores[1].residency_us ==
        std::vector<std::uint64_t>{900000, 100000});
  // cpu2: garbage node -> whole core degrades to the sentinel.
  CHECK(snap.cores[2].residency_us.empty());
  // cpu3: no cpuidle tree -> slot kept (position<->id alignment), sentinel.
  CHECK(snap.cores[3].residency_us.empty());
  CHECK(snap.cores[4].residency_us == std::vector<std::uint64_t>{42});
}

TEST_CASE("partial state set degrades the whole core") {
  TempTree t("partial");
  t.WriteResidency(0, 0, "1000");
  // state1 exists but has no residency node (e.g. a driver that registers
  // states lazily): summing only state0 would fabricate load.
  t.WriteSys("devices/system/cpu/cpu0/cpuidle/state1/name", "CPUIDLE\n");
  const om::cpu_idle::Snapshot snap = om::cpu_idle::read_snapshot(t.root());
  REQUIRE(snap.cores.size() == 1);
  CHECK(snap.cores[0].core_id == 0);
  CHECK(snap.cores[0].residency_us.empty());
}

TEST_CASE("empty cpuidle dir (no states) degrades to the sentinel") {
  TempTree t("nostates");
  t.WriteSys("devices/system/cpu/cpu0/cpuidle/.keep", "");
  const om::cpu_idle::Snapshot snap = om::cpu_idle::read_snapshot(t.root());
  REQUIRE(snap.cores.size() == 1);
  CHECK(snap.cores[0].residency_us.empty());
}

TEST_CASE("residency parsing: whitespace, negative, overflow, empty, zero") {
  TempTree t("parse");
  t.WriteResidency(0, 0, "  12345\r\n");  // trimmed, CRLF tolerated
  t.WriteResidency(1, 0, "-5");           // negative is not a u64
  t.WriteResidency(2, 0, "99999999999999999999999999");  // overflow
  t.WriteResidency(3, 0, "");             // empty
  t.WriteResidency(4, 0, "0");            // zero IS a valid reading
  const om::cpu_idle::Snapshot snap = om::cpu_idle::read_snapshot(t.root());
  REQUIRE(snap.cores.size() == 5);
  CHECK(snap.cores[0].residency_us == std::vector<std::uint64_t>{12345});
  CHECK(snap.cores[1].residency_us.empty());
  CHECK(snap.cores[2].residency_us.empty());
  CHECK(snap.cores[3].residency_us.empty());
  CHECK(snap.cores[4].residency_us == std::vector<std::uint64_t>{0});
}

TEST_CASE("missing tree: empty snapshot, never a crash") {
  TempTree t("missing");  // empty proc/ + sys/ dirs, nothing else
  CHECK(om::cpu_idle::read_snapshot(t.root()).cores.empty());

  // A root pointing at paths that do not exist at all.
  const om::ProcfsRoot bogus("/om-cpu-idle-no-such-root",
                             "/om-cpu-idle-no-such-root/sys");
  CHECK(om::cpu_idle::read_snapshot(bogus).cores.empty());
}

TEST_CASE("cpu dir without cpu entries: empty snapshot") {
  TempTree t("nocpu");
  t.WriteSys("devices/system/cpu/cpufreq/policy0/scaling_cur_freq", "1800000");
  t.WriteSys("devices/system/cpu/notacpu/x", "1");
  CHECK(om::cpu_idle::read_snapshot(t.root()).cores.empty());
}

}  // namespace cpuidle collector

// ---------------------------------------------------------------------------
// 2. Delta engine
// ---------------------------------------------------------------------------
TEST_SUITE("cpuidle delta engine") {

TEST_CASE("first tick stores the baseline and reports nothing") {
  om::cpu_idle::IdleDeltaEngine e;
  CHECK_FALSE(e.has_previous());
  const auto out =
      e.update(MakeSnap({{0, {1000, 2000}}, {1, {500}}}), 1.0);
  // Same first-tick semantics as om::CpuDeltaEngine: empty vector (the data
  // layer keys core count off this size -> honest placeholder, not N cells).
  CHECK(out.empty());
  CHECK(e.has_previous());
}

TEST_CASE("known residency deltas produce the expected busy%") {
  om::cpu_idle::IdleDeltaEngine e;
  e.update(MakeSnap({{0, {1000, 2000}}, {1, {500}}}), 1.0);
  // cpu0: idle grew 300+400 = 700 us in a 1 s window -> busy 99.93%.
  // cpu1: idle unchanged -> fully busy, 100%.
  const auto out =
      e.update(MakeSnap({{0, {1300, 2400}}, {1, {500}}}), 1.0);
  REQUIRE(out.size() == 2);
  REQUIRE(out[0].has_value());
  CHECK(*out[0] == doctest::Approx(99.93));
  REQUIRE(out[1].has_value());
  CHECK(*out[1] == doctest::Approx(100.0));
}

TEST_CASE("fully idle core reports 0%") {
  om::cpu_idle::IdleDeltaEngine e;
  e.update(MakeSnap({{0, {100, 200}}}), 2.0);
  // idle grew 1 s + 1 s == the whole 2 s elapsed window -> 0% busy.
  const auto out = e.update(MakeSnap({{0, {1000100, 1000200}}}), 2.0);
  REQUIRE(out.size() == 1);
  REQUIRE(out[0].has_value());
  CHECK(*out[0] == doctest::Approx(0.0));
}

TEST_CASE("idle beyond elapsed (unit mismatch / garbage) degrades") {
  om::cpu_idle::IdleDeltaEngine e;
  e.update(MakeSnap({{0, {0}}}), 1.0);
  // 2 s of "idle" in a 1 s window: the residency unit is not what we assume
  // (e.g. a nanosecond-exposing kernel) or the counters are garbage.
  const auto out = e.update(MakeSnap({{0, {2000000}}}), 1.0);
  REQUIRE(out.size() == 1);
  CHECK_FALSE(out[0].has_value());

  // Orders-of-magnitude garbage (ns-scale counters) degrades too.
  om::cpu_idle::IdleDeltaEngine e2;
  e2.update(MakeSnap({{0, {0}}}), 1.0);
  const auto out2 = e2.update(MakeSnap({{0, {1000000000}}}), 1.0);
  REQUIRE(out2.size() == 1);
  CHECK_FALSE(out2[0].has_value());
}

TEST_CASE("slack overshoot clamps to 0 instead of going negative") {
  om::cpu_idle::IdleDeltaEngine e;
  e.update(MakeSnap({{0, {0}}}), 1.0);
  // 1.04 s of idle in a 1.0 s window: within the documented 50 ms read-jitter
  // slack, so the (slightly negative) result clamps to 0 rather than
  // degrading — the counters are healthy, the read paths just are not atomic.
  const auto out = e.update(MakeSnap({{0, {1040000}}}), 1.0);
  REQUIRE(out.size() == 1);
  REQUIRE(out[0].has_value());
  CHECK(*out[0] == doctest::Approx(0.0));
}

TEST_CASE("counter reset degrades that core only") {
  om::cpu_idle::IdleDeltaEngine e;
  e.update(MakeSnap({{0, {1000000}}, {1, {1000000}}}), 1.0);
  // cpu0's counter went backwards (core re-registered / counter reset);
  // cpu1 is healthy and must still report.
  const auto out =
      e.update(MakeSnap({{0, {500}}, {1, {1500000}}}), 1.0);
  REQUIRE(out.size() == 2);
  CHECK_FALSE(out[0].has_value());
  REQUIRE(out[1].has_value());
  CHECK(*out[1] == doctest::Approx(50.0));  // 0.5 s idle in 1 s
}

TEST_CASE("state-count change between ticks degrades") {
  om::cpu_idle::IdleDeltaEngine e;
  e.update(MakeSnap({{0, {1000, 2000}}}), 1.0);
  // The cpuidle driver re-registered with a different state count: the
  // positional deltas cannot be matched reliably.
  const auto out = e.update(MakeSnap({{0, {1000, 2000, 0}}}), 1.0);
  REQUIRE(out.size() == 1);
  CHECK_FALSE(out[0].has_value());
}

TEST_CASE("hotplugged core degrades on reappearance") {
  om::cpu_idle::IdleDeltaEngine e;
  e.update(MakeSnap({{0, {0}}, {1, {0}}}), 1.0);
  // Core 1 disappears (offline): only core 0 is reported (0.2 s idle -> 80%).
  const auto mid = e.update(MakeSnap({{0, {200000}}}), 1.0);
  REQUIRE(mid.size() == 1);
  REQUIRE(mid[0].has_value());
  CHECK(*mid[0] == doctest::Approx(80.0));
  // Core 1 comes back with NEW counters: no previous sample to difference
  // against -> unavailable (never another core's idle time misattributed).
  const auto out = e.update(MakeSnap({{0, {400000}}, {1, {99999}}}), 1.0);
  REQUIRE(out.size() == 2);
  REQUIRE(out[0].has_value());
  CHECK(*out[0] == doctest::Approx(80.0));
  CHECK_FALSE(out[1].has_value());
}

TEST_CASE("non-positive or NaN elapsed marks every core unavailable") {
  for (const double bad : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN()}) {
    om::cpu_idle::IdleDeltaEngine e;
    e.update(MakeSnap({{0, {1000}}, {1, {1000}}}), 1.0);
    const auto out = e.update(MakeSnap({{0, {1500}}, {1, {1500}}}), bad);
    REQUIRE(out.size() == 2);
    CHECK_FALSE(out[0].has_value());
    CHECK_FALSE(out[1].has_value());
  }
}

TEST_CASE("summed deltas that would overflow u64 degrade") {
  om::cpu_idle::IdleDeltaEngine e;
  e.update(MakeSnap({{0, {0, 0}}}), 1.0);
  // Two huge per-state deltas whose SUM wraps: a garbage node must not sneak
  // past the unit check as a small wrapped value.
  constexpr std::uint64_t kHalf =
      std::numeric_limits<std::uint64_t>::max() / 2 + 1;
  const auto out = e.update(MakeSnap({{0, {kHalf, kHalf}}}), 1.0);
  REQUIRE(out.size() == 1);
  CHECK_FALSE(out[0].has_value());
}

TEST_CASE("empty residency sentinel degrades per core") {
  om::cpu_idle::IdleDeltaEngine e;
  e.update(MakeSnap({{0, {1000000}}, {1, {1000000}}}), 1.0);
  // cpu1's cpuidle tree vanished between ticks: sentinel, degrade that core.
  const auto out = e.update(MakeSnap({{0, {1100000}}, {1, {}}}), 1.0);
  REQUIRE(out.size() == 2);
  REQUIRE(out[0].has_value());
  CHECK(*out[0] == doctest::Approx(90.0));  // 0.1 s idle in 1 s
  CHECK_FALSE(out[1].has_value());
}

TEST_CASE("reset() restores first-tick semantics") {
  om::cpu_idle::IdleDeltaEngine e;
  e.update(MakeSnap({{0, {1000}}}), 1.0);
  e.reset();
  CHECK_FALSE(e.has_previous());
  const auto out = e.update(MakeSnap({{0, {9999}}}), 1.0);
  CHECK(out.empty());  // baseline again, nothing reported
}

}  // namespace cpuidle delta engine

// ---------------------------------------------------------------------------
// 3. Sampler fallback integration
// ---------------------------------------------------------------------------
TEST_SUITE("sampler cpuidle fallback") {

TEST_CASE("no /proc/stat: cpuidle residency drives core_busy_pct") {
  TempTree t("sampler_idle");  // NO stat file -> stat.cores empty -> fallback
  t.WriteResidency(0, 0, "1000000");
  t.WriteResidency(0, 1, "0");
  t.WriteResidency(1, 0, "500000");

  om::Sampler s(t.root());
  const om::Snapshot& s1 = s.tick(1.0);
  // First tick: baseline only — same semantics as the jiffy engine.
  CHECK(s1.cpu.core_busy_pct.empty());
  // The AGGREGATE stays unavailable without /proc/stat (honest "-"; the
  // cpuidle path is per-core only).
  CHECK_FALSE(s1.cpu.total_busy_pct.has_value());

  // cpu0: +0.5 s idle in 1 s -> 50%. cpu1: +0.25 s idle -> 75%.
  t.WriteResidency(0, 0, "1500000");
  t.WriteResidency(1, 0, "750000");
  const om::Snapshot& s2 = s.tick(1.0);
  REQUIRE(s2.cpu.core_busy_pct.size() == 2);
  REQUIRE(s2.cpu.core_busy_pct[0].has_value());
  CHECK(*s2.cpu.core_busy_pct[0] == doctest::Approx(50.0));
  REQUIRE(s2.cpu.core_busy_pct[1].has_value());
  CHECK(*s2.cpu.core_busy_pct[1] == doctest::Approx(75.0));
}

TEST_CASE("readable /proc/stat: the jiffy engine stays the authority") {
  TempTree t("sampler_jiffy");
  t.WriteProc("stat", kStatA);
  // A cpuidle tree that WOULD report 0% busy (idle grew by the full window).
  // If the fallback ever mixed with or replaced the jiffy source, these
  // numbers would surface instead.
  t.WriteResidency(0, 0, "0");
  t.WriteResidency(1, 0, "0");

  om::Sampler s(t.root());
  s.tick(1.0);
  t.WriteProc("stat", kStatB);
  t.WriteResidency(0, 0, "1000000");
  t.WriteResidency(1, 0, "1000000");
  const om::Snapshot& s2 = s.tick(1.0);

  // Collector parity: expected values computed with the core primitives.
  const om::CpuStatSample a = om::parse_cpu_stat(kStatA);
  const om::CpuStatSample b = om::parse_cpu_stat(kStatB);
  REQUIRE(a.cores.size() == 2);
  REQUIRE(b.cores.size() == 2);
  REQUIRE(s2.cpu.core_busy_pct.size() == b.cores.size());
  double expect0 = -1.0;
  double expect1 = -1.0;
  for (const auto& cb : b.cores) {
    for (const auto& ca : a.cores) {
      if (ca.core_id != cb.core_id) continue;
      const auto v = om::cpu_busy_pct(ca.times, cb.times);
      REQUIRE(v.has_value());
      if (cb.core_id == 0) expect0 = *v;
      if (cb.core_id == 1) expect1 = *v;
    }
  }
  CHECK(expect0 > 0.0);  // non-zero, so "not the cpuidle 0%" is meaningful
  CHECK(expect1 > 0.0);
  REQUIRE(s2.cpu.core_busy_pct[0].has_value());
  CHECK(*s2.cpu.core_busy_pct[0] == doctest::Approx(expect0));
  REQUIRE(s2.cpu.core_busy_pct[1].has_value());
  CHECK(*s2.cpu.core_busy_pct[1] == doctest::Approx(expect1));
  // Explicitly NOT the cpuidle answer (0% for both cores).
  CHECK(*s2.cpu.core_busy_pct[0] != doctest::Approx(0.0));
  CHECK(*s2.cpu.core_busy_pct[1] != doctest::Approx(0.0));
}

TEST_CASE("emulator-like tree (cpufreq, no cpuidle): per-core degrades") {
  TempTree t("sampler_emu");  // no stat; cpu dirs with cpufreq but no cpuidle
  t.WriteSys("devices/system/cpu/cpu0/online", "1\n");
  t.WriteSys("devices/system/cpu/cpu1/online", "1\n");
  t.WriteSys("devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "1\n");
  t.WriteSys("devices/system/cpu/cpu1/cpufreq/scaling_cur_freq", "2\n");

  om::Sampler s(t.root());
  s.tick(1.0);
  const om::Snapshot& s2 = s.tick(1.0);
  // Core SLOTS survive (position<->id alignment for the frequency mapping),
  // but every value is the sentinel: honest "-" per core, never fabricated.
  REQUIRE(s2.cpu.core_busy_pct.size() == 2);
  CHECK_FALSE(s2.cpu.core_busy_pct[0].has_value());
  CHECK_FALSE(s2.cpu.core_busy_pct[1].has_value());
}

TEST_CASE("reset_delta() resets the idle engine too") {
  TempTree t("sampler_reset");
  t.WriteResidency(0, 0, "1000000");
  om::Sampler s(t.root());
  s.tick(1.0);
  t.WriteResidency(0, 0, "1500000");
  const om::Snapshot& s2 = s.tick(1.0);
  REQUIRE(s2.cpu.core_busy_pct.size() == 1);
  REQUIRE(s2.cpu.core_busy_pct[0].has_value());

  s.reset_delta();
  const om::Snapshot& s3 = s.tick(1.0);
  // First-tick semantics again: nothing reported until a new baseline exists.
  CHECK(s3.cpu.core_busy_pct.empty());
}

}  // namespace sampler cpuidle fallback