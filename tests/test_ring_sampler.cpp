// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// RingBuffer semantics (fixed capacity, no growth, oldest-overwrite) and
// Sampler end-to-end behavior against the fixture roots (SPEC §5).

#include <doctest/doctest.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "core/om_core.hpp"
#include "test_util.hpp"

TEST_SUITE("ring buffer") {

TEST_CASE("empty ring: size 0, no samples") {
  om::RingBuffer<int, 4> r;
  CHECK(r.empty());
  CHECK_FALSE(r.full());
  CHECK(r.size() == 0);
  CHECK(r.capacity() == 4);
}

TEST_CASE("push below capacity: oldest->newest order preserved") {
  om::RingBuffer<int, 4> r;
  for (int i = 1; i <= 3; ++i) r.push(i);
  CHECK(r.size() == 3);
  CHECK_FALSE(r.full());
  CHECK(r[0] == 1);
  CHECK(r[1] == 2);
  CHECK(r[2] == 3);
  CHECK(r.oldest() == 1);
  CHECK(r.newest() == 3);
}

TEST_CASE("push beyond capacity: oldest overwritten, capacity fixed") {
  om::RingBuffer<int, 4> r;
  for (int i = 1; i <= 10; ++i) r.push(i);
  CHECK(r.size() == 4);
  CHECK(r.full());
  // Last 4 pushes survive, oldest first.
  CHECK(r[0] == 7);
  CHECK(r[1] == 8);
  CHECK(r[2] == 9);
  CHECK(r[3] == 10);
  CHECK(r.oldest() == 7);
  CHECK(r.newest() == 10);
}

TEST_CASE("iteration visits oldest->newest exactly size() times") {
  om::RingBuffer<int, 4> r;
  for (int i = 0; i < 6; ++i) r.push(i * 10);
  std::vector<int> seen;
  for (const int v : r) seen.push_back(v);
  REQUIRE(seen.size() == 4);
  CHECK(seen == std::vector<int>({20, 30, 40, 50}));
}

TEST_CASE("move push works for non-trivial types") {
  struct Big {
    std::vector<int> data;
  };
  om::RingBuffer<Big, 2> r;
  Big b;
  b.data = {1, 2, 3};
  r.push(std::move(b));
  b.data = {4, 5};
  r.push(std::move(b));
  REQUIRE(r.size() == 2);
  CHECK(r[0].data == std::vector<int>({1, 2, 3}));
  CHECK(r[1].data == std::vector<int>({4, 5}));
}

TEST_CASE("history capacity is 300 (SPEC §5)") {
  CHECK(om::kHistoryCapacity == 300);
  om::Sampler s;  // default root; never ticked
  CHECK(s.history().capacity() == 300);
  CHECK(s.history().size() == 0);
  CHECK_FALSE(s.has_samples());
}

}  // namespace ring buffer

TEST_SUITE("sampler") {

// Writes `content` to <dir>/<name>, creating the directory if needed.
static void write_fixture_file(const std::string& dir,
                               const std::string& name,
                               const std::string& content) {
  namespace fs = std::filesystem;
  fs::create_directories(dir);
  std::FILE* f = std::fopen((fs::path(dir) / name).string().c_str(), "wb");
  REQUIRE(f != nullptr);
  std::fwrite(content.data(), 1, content.size(), f);
  std::fclose(f);
}

TEST_CASE("tick against real fixtures: snapshot populated; static counters => zero delta") {
  om::Sampler s(testutil::real_root());
  CHECK_FALSE(s.has_samples());

  // First tick: no previous sample => rates/busy unavailable, but raw
  // counters and memory are present.
  const om::Snapshot& s1 = s.tick(1.0);
  REQUIRE(s.has_samples());
  CHECK(s.history().size() == 1);
  CHECK_FALSE(s1.cpu.total_busy_pct.has_value());
  CHECK(s1.cpu.core_busy_pct.empty());
  REQUIRE(s1.cpu.ctxt.has_value());
  REQUIRE(s1.cpu.intr.has_value());
  REQUIRE(s1.mem.info.ok);
  REQUIRE(s1.mem.info.mem_total_kb.has_value());
  REQUIRE(s1.mem.info.used_kb().has_value());
  REQUIRE(s1.uptime_s.has_value());
  REQUIRE(s1.cpu.loadavg.has_value());
  // Real host has cpufreq + a thermal zone.
  CHECK_FALSE(s1.cpu.cpufreq.empty());
  CHECK(s1.cpu.thermal.empty());  // x86_pkg_temp is not cpu/soc => filtered
  CHECK(s1.timestamp_s > 0.0);

  // Second tick against the SAME static file: counters did not advance, so
  // busy% stays unavailable (zero delta) while the flat ctxt counter yields
  // a valid 0/s rate. This is the "zero interval" degradation, end to end.
  const om::Snapshot& s2 = s.tick(1.0);
  CHECK(s.history().size() == 2);
  CHECK_FALSE(s2.cpu.total_busy_pct.has_value());
  REQUIRE(s2.cpu.ctxt_rate.has_value());
  CHECK(*s2.cpu.ctxt_rate == doctest::Approx(0.0));
  // latest() aliases the newest ring slot.
  CHECK(&s.latest() == &s2);
  CHECK(s.history().newest().timestamp_s == s2.timestamp_s);
}

TEST_CASE("end-to-end delta: two different /proc/stat snapshots => real busy%") {
  namespace fs = std::filesystem;
  const std::string dir =
      (fs::temp_directory_path() / "om_core_sampler_test").string();
  // Clean slate.
  std::error_code ec;
  fs::remove_all(dir, ec);

  const std::string stat_a = testutil::require_fixture("real/stat_a");
  const std::string stat_b = testutil::require_fixture("real/stat_b");

  write_fixture_file(dir, "stat", stat_a);
  om::Sampler s(om::ProcfsRoot(dir, dir));  // sysfs irrelevant here
  s.tick(1.0);

  write_fixture_file(dir, "stat", stat_b);  // counters advanced
  const om::Snapshot& s2 = s.tick(1.0);
  REQUIRE(s2.cpu.total_busy_pct.has_value());
  CHECK(*s2.cpu.total_busy_pct >= 0.0);
  CHECK(*s2.cpu.total_busy_pct <= 100.0);
  CHECK_FALSE(s2.cpu.core_busy_pct.empty());
  for (const auto& c : s2.cpu.core_busy_pct) {
    REQUIRE(c.has_value());
    CHECK(*c >= 0.0);
    CHECK(*c <= 100.0);
  }

  fs::remove_all(dir, ec);
}

TEST_CASE("missing nodes: all-unavailable snapshot, tick still succeeds") {
  const om::ProcfsRoot root("/nonexistent-proc-root-om", "/nonexistent-sys-root-om");
  om::Sampler s(root);
  const om::Snapshot& snap = s.tick(1.0);
  CHECK_FALSE(snap.cpu.total_busy_pct.has_value());
  CHECK_FALSE(snap.mem.info.ok);
  CHECK_FALSE(snap.uptime_s.has_value());
  CHECK(snap.cpu.cpufreq.empty());
  CHECK(snap.cpu.thermal.empty());
  CHECK_FALSE(snap.cpu.loadavg.has_value());
  CHECK(s.history().size() == 1);  // history grows regardless
}

TEST_CASE("synthetic sys tree: cpufreq/thermal picked up even without proc nodes") {
  const om::ProcfsRoot root(testutil::fixture("synth/proc"),
                            testutil::fixture("synth/sys"));
  om::Sampler s(root);
  const om::Snapshot& snap = s.tick(1.0);
  // synth/proc has no file named exactly "stat"/"meminfo"/... => proc metrics
  // unavailable; synth/sys HAS cpufreq + cpu/soc thermal zones.
  CHECK_FALSE(snap.mem.info.ok);
  CHECK_FALSE(snap.cpu.cpufreq.empty());
  CHECK(snap.cpu.thermal.size() == 4);  // cpu-thermal, SOC_Thermal, cpu-0-thermal, soc-temp
}

TEST_CASE("tick() convenience overload measures elapsed internally") {
  om::Sampler s(testutil::real_root());
  s.tick();
  s.tick();
  CHECK(s.history().size() == 2);
  // Elapsed between two immediate ticks is tiny but positive; rates must be
  // finite (never inf/NaN) even for a ~0s interval.
  const auto& latest = s.latest();
  if (latest.cpu.ctxt_rate.has_value()) {
    CHECK(std::isfinite(*latest.cpu.ctxt_rate));
  }
}

TEST_CASE("reset_delta: next tick reports unavailable rates again") {
  om::Sampler s(testutil::real_root());
  s.tick(1.0);
  s.tick(1.0);
  // Static fixture => busy unavailable even after two ticks; but the engine
  // DOES have a previous sample now (ctxt rate is computable as 0/s).
  REQUIRE(s.latest().cpu.ctxt_rate.has_value());
  s.reset_delta();
  const om::Snapshot& s3 = s.tick(1.0);
  CHECK_FALSE(s3.cpu.total_busy_pct.has_value());
  CHECK(s3.cpu.core_busy_pct.empty());
  CHECK_FALSE(s3.cpu.ctxt_rate.has_value());  // engine was reset
}

TEST_CASE("clear_history: ring emptied, latest falls back to empty snapshot") {
  om::Sampler s(testutil::real_root());
  s.tick(1.0);
  REQUIRE(s.has_samples());
  s.clear_history();
  CHECK_FALSE(s.has_samples());
  CHECK(s.history().size() == 0);
  CHECK_FALSE(s.latest().mem.info.ok);
}

TEST_CASE("history wraps at 300 keeping the newest 300 timestamps") {
  om::Sampler s(testutil::real_root());
  // 305 ticks: ring must hold exactly 300, oldest dropped first.
  // (Fast: fixture reads only; no sleeping.)
  for (int i = 0; i < 305; ++i) s.tick(0.001);
  CHECK(s.history().size() == 300);
  CHECK(s.history().full());
  // Timestamps are monotonic non-decreasing across the retained window.
  double prev = -1.0;
  for (const auto& snap : s.history()) {
    CHECK(snap.timestamp_s >= prev);
    prev = snap.timestamp_s;
  }
}

}  // namespace sampler

TEST_SUITE("procfs root injection") {

TEST_CASE("default root is /proc + /sys (SPEC §4.4)") {
  const om::ProcfsRoot r;
  CHECK(r.proc == "/proc");
  CHECK(r.sys == "/sys");
}

TEST_CASE("path joining collapses separators correctly") {
  const om::ProcfsRoot a("/proc");
  CHECK(a.proc_path("stat") == "/proc/stat");
  CHECK(a.sys_path("class/thermal") == "/sys/class/thermal");

  const om::ProcfsRoot b("/proc/");
  CHECK(b.proc_path("stat") == "/proc/stat");

  const om::ProcfsRoot c("/fixture/root");
  CHECK(c.proc_path("/stat") == "/fixture/root/stat");
}

TEST_CASE("single-arg constructor keeps default sysfs root") {
  const om::ProcfsRoot r("/some/proc");
  CHECK(r.proc == "/some/proc");
  CHECK(r.sys == "/sys");
}

}  // namespace procfs root injection