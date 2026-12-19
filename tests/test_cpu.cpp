// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CPU collectors: /proc/stat parsing + delta engine, loadavg, cpufreq,
// thermal zones. Real fixtures captured from a 24-core x86_64 Linux host;
// synthetic edge fixtures for missing fields / empty / garbage / zero-interval
// / core-count change (SPEC §11.1: corruption cases are first-class tests).

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>

#include "core/om_core.hpp"
#include "test_util.hpp"

using om::CpuJiffies;
using om::CpuStatSample;

TEST_SUITE("cpu_stat parsing") {

TEST_CASE("real /proc/stat: aggregate + 24 per-core lines + ctxt/intr") {
  const auto text = testutil::require_fixture("real/stat_a");
  const CpuStatSample s = om::parse_cpu_stat(text);
  REQUIRE(s.ok);
  REQUIRE(s.total.has_value());
  // Real kernel line: cpu user nice system idle iowait irq softirq steal ...
  CHECK(s.total->user > 0);
  CHECK(s.total->idle > 0);
  CHECK(s.total->total() >= s.total->busy());
  CHECK(s.cores.size() == 24);
  // Core ids must be 0..23 exactly once, in file order.
  for (std::size_t i = 0; i < s.cores.size(); ++i) {
    CHECK(s.cores[i].core_id == static_cast<int>(i));
  }
  CHECK(s.ctxt.has_value());
  CHECK(*s.ctxt > 0);
  CHECK(s.intr.has_value());
  CHECK(*s.intr > 0);
}

TEST_CASE("two real snapshots ~1s apart produce sane busy% deltas") {
  const CpuStatSample a = om::parse_cpu_stat(testutil::require_fixture("real/stat_a"));
  const CpuStatSample b = om::parse_cpu_stat(testutil::require_fixture("real/stat_b"));
  REQUIRE(a.ok);
  REQUIRE(b.ok);
  // Counters are monotonic between the two captures.
  REQUIRE(b.total->total() >= a.total->total());

  om::CpuDeltaEngine eng;
  eng.update(a, 0.0);  // primes; first result is unavailable by design
  const om::CpuUsage u = eng.update(b, 1.2);

  REQUIRE(u.total_busy_pct.has_value());
  CHECK(*u.total_busy_pct >= 0.0);
  CHECK(*u.total_busy_pct <= 100.0);
  // The idle machine between captures: mostly idle, but never negative.
  CHECK(*u.total_busy_pct < 50.0);

  REQUIRE(u.core_busy_pct.size() == b.cores.size());
  for (const auto& c : u.core_busy_pct) {
    REQUIRE(c.has_value());
    CHECK(*c >= 0.0);
    CHECK(*c <= 100.0);
  }
  // Rates over ~1.2s: non-negative and finite.
  REQUIRE(u.ctxt_rate.has_value());
  CHECK(*u.ctxt_rate >= 0.0);
  REQUIRE(u.intr_rate.has_value());
  CHECK(*u.intr_rate >= 0.0);
}

TEST_CASE("first delta tick yields unavailable (no previous sample)") {
  om::CpuDeltaEngine eng;
  const CpuStatSample a = om::parse_cpu_stat(testutil::require_fixture("real/stat_a"));
  REQUIRE(a.ok);
  const om::CpuUsage u = eng.update(a, 1.0);
  CHECK_FALSE(u.total_busy_pct.has_value());
  CHECK(u.core_busy_pct.empty());
  CHECK_FALSE(u.ctxt_rate.has_value());
  CHECK_FALSE(u.intr_rate.has_value());
  CHECK(eng.has_previous());
}

TEST_CASE("zero interval: identical counters => busy% unavailable, not NaN/0") {
  const CpuStatSample a = om::parse_cpu_stat(testutil::require_fixture("real/stat_a"));
  REQUIRE(a.ok);
  om::CpuDeltaEngine eng;
  eng.update(a, 1.0);
  const om::CpuUsage u = eng.update(a, 0.0);  // same sample, zero elapsed
  CHECK_FALSE(u.total_busy_pct.has_value());
  for (const auto& c : u.core_busy_pct) CHECK_FALSE(c.has_value());
  CHECK_FALSE(u.ctxt_rate.has_value());
  CHECK_FALSE(u.intr_rate.has_value());
}

TEST_CASE("counter reset (cur < prev) => unavailable, never wraps") {
  CpuJiffies prev{};
  prev.user = 1000;
  prev.idle = 5000;
  CpuJiffies cur = prev;
  cur.user = 10;  // "reset"
  cur.idle = 20;
  CHECK_FALSE(om::cpu_busy_pct(prev, cur).has_value());
  CHECK_FALSE(om::counter_rate(1000, 10, 1.0).has_value());
}

TEST_CASE("busy% math: known jiffy deltas") {
  CpuJiffies prev{};
  prev.user = 100;
  prev.nice = 0;
  prev.system = 50;
  prev.idle = 800;
  prev.iowait = 50;
  CpuJiffies cur = prev;
  cur.user = 200;   // +100 busy
  cur.system = 100; // +50 busy
  cur.idle = 900;   // +100 idle
  cur.iowait = 50;  // +0
  // total delta = 250, busy delta = 150 => 60%
  const auto pct = om::cpu_busy_pct(prev, cur);
  REQUIRE(pct.has_value());
  CHECK(*pct == doctest::Approx(60.0));
}

TEST_CASE("all-busy interval => 100%") {
  CpuJiffies prev{};
  prev.user = 0;
  prev.idle = 100;
  CpuJiffies cur = prev;
  cur.user = 500;
  cur.idle = 100;
  const auto pct = om::cpu_busy_pct(prev, cur);
  REQUIRE(pct.has_value());
  CHECK(*pct == doctest::Approx(100.0));
}

TEST_CASE("all-idle interval => 0%") {
  CpuJiffies prev{};
  prev.user = 100;
  prev.idle = 100;
  CpuJiffies cur = prev;
  cur.user = 100;
  cur.idle = 600;
  const auto pct = om::cpu_busy_pct(prev, cur);
  REQUIRE(pct.has_value());
  CHECK(*pct == doctest::Approx(0.0));
}

TEST_CASE("guest fields excluded from total (kernel double-counts them)") {
  // "cpu user nice system idle iowait irq softirq steal guest guest_nice"
  const std::string text =
      "cpu  100 0 50 800 50 10 10 0 300 300\n"
      "ctxt 1\nintr 2 3 4\n";
  const CpuStatSample s = om::parse_cpu_stat(text);
  REQUIRE(s.ok);
  REQUIRE(s.total.has_value());
  // total must be 100+0+50+800+50+10+10+0 = 1020, NOT 1620.
  CHECK(s.total->total() == 1020);
  CHECK(s.total->busy() == 170);  // 1020 - 800 - 50
  CHECK(s.ctxt.value() == 1);
  CHECK(s.intr.value() == 2);  // only the total, not the per-irq list
}

TEST_CASE("short cpu line (4 fields) parses; 3 fields is rejected") {
  const std::string ok4 = "cpu  1 2 3 4\n";
  const CpuStatSample s4 = om::parse_cpu_stat(ok4);
  REQUIRE(s4.ok);
  REQUIRE(s4.total.has_value());
  CHECK(s4.total->total() == 10);

  const std::string bad3 = "cpu  1 2 3\nctxt 7\n";
  const CpuStatSample s3 = om::parse_cpu_stat(bad3);
  CHECK_FALSE(s3.ok);
  CHECK_FALSE(s3.total.has_value());
  CHECK(s3.ctxt.value() == 7);  // other lines still parsed
}

TEST_CASE("empty /proc/stat => unavailable, no crash") {
  const CpuStatSample s = om::parse_cpu_stat(testutil::require_fixture("synth/proc/stat_empty"));
  CHECK_FALSE(s.ok);
  CHECK_FALSE(s.total.has_value());
  CHECK(s.cores.empty());
  CHECK_FALSE(s.ctxt.has_value());
  CHECK_FALSE(s.intr.has_value());
}

TEST_CASE("garbage /proc/stat => unavailable, no crash") {
  const CpuStatSample s = om::parse_cpu_stat(testutil::require_fixture("synth/proc/stat_garbage"));
  CHECK_FALSE(s.ok);
  CHECK_FALSE(s.total.has_value());
  CHECK(s.cores.empty());
  CHECK_FALSE(s.ctxt.has_value());
  CHECK_FALSE(s.intr.has_value());
}

TEST_CASE("missing trailing jiffy fields default to zero") {
  // Old kernels emit only 4-7 fields; missing iowait/irq/softirq/steal = 0.
  const std::string text = "cpu  10 20 30 40\n";
  const CpuStatSample s = om::parse_cpu_stat(text);
  REQUIRE(s.ok);
  REQUIRE(s.total.has_value());
  CHECK(s.total->iowait == 0);
  CHECK(s.total->irq == 0);
  CHECK(s.total->softirq == 0);
  CHECK(s.total->steal == 0);
  CHECK(s.total->total() == 100);
}

TEST_CASE("core-count change between samples: matched cores delta, new cores unavailable") {
  const CpuStatSample four = om::parse_cpu_stat(testutil::require_fixture("synth/proc/stat_cores4"));
  const CpuStatSample eight = om::parse_cpu_stat(testutil::require_fixture("synth/proc/stat_cores8"));
  REQUIRE(four.ok);
  REQUIRE(eight.ok);
  CHECK(four.cores.size() == 4);
  CHECK(eight.cores.size() == 8);

  om::CpuDeltaEngine eng;
  eng.update(four, 1.0);
  const om::CpuUsage u = eng.update(eight, 1.0);

  REQUIRE(u.total_busy_pct.has_value());
  REQUIRE(u.core_busy_pct.size() == 8);
  // Cores 0-3 existed before: deltas computable.
  for (std::size_t i = 0; i < 4; ++i) {
    INFO("core index " << i);
    REQUIRE(u.core_busy_pct[i].has_value());
    CHECK(*u.core_busy_pct[i] >= 0.0);
    CHECK(*u.core_busy_pct[i] <= 100.0);
  }
  // Cores 4-7 are new (hotplug): no previous sample => unavailable.
  for (std::size_t i = 4; i < 8; ++i) {
    INFO("core index " << i);
    CHECK_FALSE(u.core_busy_pct[i].has_value());
  }
}

TEST_CASE("core ids matched by id, not position (renumbered/hotplug safe)") {
  // prev: cores 0 and 2. cur: cores 0, 1, 2 (core 1 reappeared).
  const std::string prev_text =
      "cpu  100 0 0 900 0 0 0 0\n"
      "cpu0 50 0 0 450 0 0 0 0\n"
      "cpu2 50 0 0 450 0 0 0 0\n";
  const std::string cur_text =
      "cpu  200 0 0 1800 0 0 0 0\n"
      "cpu0 60 0 0 540 0 0 0 0\n"
      "cpu1 40 0 0 360 0 0 0 0\n"
      "cpu2 60 0 0 540 0 0 0 0\n";
  const CpuStatSample p = om::parse_cpu_stat(prev_text);
  const CpuStatSample c = om::parse_cpu_stat(cur_text);
  REQUIRE(p.ok);
  REQUIRE(c.ok);

  om::CpuDeltaEngine eng;
  eng.update(p, 1.0);
  const om::CpuUsage u = eng.update(c, 1.0);
  REQUIRE(u.core_busy_pct.size() == 3);
  CHECK(u.core_busy_pct[0].has_value());  // core 0 matched
  CHECK_FALSE(u.core_busy_pct[1].has_value());  // core 1: no previous
  CHECK(u.core_busy_pct[2].has_value());  // core 2 matched by id
}

TEST_CASE("huge core id line is skipped, not wrapped negative") {
  const std::string text =
      "cpu  1 2 3 4\n"
      "cpu99999999999999 1 2 3 4\n"
      "cpu1 5 6 7 8\n";
  const CpuStatSample s = om::parse_cpu_stat(text);
  REQUIRE(s.ok);
  REQUIRE(s.cores.size() == 1);
  CHECK(s.cores[0].core_id == 1);
}

}  // namespace cpu_stat parsing

TEST_SUITE("loadavg") {

TEST_CASE("real /proc/loadavg") {
  const auto l = om::parse_loadavg(testutil::require_fixture("real/loadavg"));
  REQUIRE(l.has_value());
  CHECK(l->l1 >= 0.0);
  CHECK(l->l5 >= 0.0);
  CHECK(l->l15 >= 0.0);
  CHECK(l->l1 < 1000.0);
  REQUIRE(l->running_processes.has_value());
  REQUIRE(l->total_processes.has_value());
  CHECK(*l->running_processes >= 0);
  CHECK(*l->total_processes > 0);
  CHECK(l->last_pid.has_value());
}

TEST_CASE("garbage loadavg => nullopt") {
  CHECK_FALSE(om::parse_loadavg(testutil::require_fixture("synth/proc/loadavg_garbage")).has_value());
  CHECK_FALSE(om::parse_loadavg("").has_value());
  CHECK_FALSE(om::parse_loadavg("1.0 2.0").has_value());  // too few fields
}

TEST_CASE("loadavg without running/total and pid fields still parses") {
  const auto l = om::parse_loadavg("0.5 0.6 0.7");
  REQUIRE(l.has_value());
  CHECK(l->l1 == doctest::Approx(0.5));
  CHECK_FALSE(l->running_processes.has_value());
  CHECK_FALSE(l->total_processes.has_value());
  CHECK_FALSE(l->last_pid.has_value());
}

}  // namespace loadavg

TEST_SUITE("cpufreq") {

TEST_CASE("real sysfs tree: policy0 grouped, symlink resolved") {
  const auto policies = om::read_cpufreq(testutil::real_root());
  REQUIRE(policies.size() == 1);
  const auto& p = policies[0];
  CHECK(p.policy == "policy0");
  REQUIRE(p.cpus.size() == 1);
  CHECK(p.cpus[0] == 0);
  REQUIRE(p.cur_freq_khz.has_value());
  CHECK(*p.cur_freq_khz == 1200000);
  REQUIRE(p.max_freq_khz.has_value());
  CHECK(*p.max_freq_khz == 2900000);
  REQUIRE(p.min_freq_khz.has_value());
  CHECK(*p.min_freq_khz == 1200000);
  CHECK(p.governor == "schedutil");
}

TEST_CASE("synthetic tree: grouping by policy, missing/garbage nodes tolerated") {
  const auto policies = om::read_cpufreq(testutil::synth_root());
  // cpu0,cpu1 -> policy0; cpu2 -> policy1; cpu4 has no cpufreq dir (skipped);
  // policy2 exists but no cpu links to it in this fixture (not enumerated).
  REQUIRE(policies.size() == 2);

  auto p0 = std::find_if(policies.begin(), policies.end(),
                         [](const om::CpuFreqPolicy& p) { return p.policy == "policy0"; });
  REQUIRE(p0 != policies.end());
  CHECK(p0->cpus == std::vector<int>({0, 1}));
  REQUIRE(p0->cur_freq_khz.has_value());
  CHECK(*p0->cur_freq_khz == 1800000);
  CHECK(p0->governor == "schedutil");

  auto p1 = std::find_if(policies.begin(), policies.end(),
                         [](const om::CpuFreqPolicy& p) { return p.policy == "policy1"; });
  REQUIRE(p1 != policies.end());
  CHECK(p1->cpus == std::vector<int>({2}));
  // 23-digit "frequency" overflows u64 parsing => unavailable, not garbage.
  CHECK_FALSE(p1->cur_freq_khz.has_value());
  // Multi-word governor: kept verbatim (UI decides), never crashes.
  CHECK(p1->governor == "schedutil performance");
}

TEST_CASE("garbage/empty frequency nodes => nullopt, no crash") {
  // sys_garbage tree: cpu0 -> policyx with scaling_cur_freq="notafreq" and an
  // empty scaling_max_freq; no scaling_governor at all.
  const om::ProcfsRoot root(testutil::fixture("synth/proc"),
                            testutil::fixture("synth/sys_garbage"));
  const auto policies = om::read_cpufreq(root);
  REQUIRE(policies.size() == 1);
  CHECK(policies[0].policy == "policyx");
  REQUIRE(policies[0].cpus.size() == 1);
  CHECK(policies[0].cpus[0] == 0);
  CHECK_FALSE(policies[0].cur_freq_khz.has_value());   // "notafreq"
  CHECK_FALSE(policies[0].max_freq_khz.has_value());   // empty file
  CHECK_FALSE(policies[0].min_freq_khz.has_value());   // missing file
  CHECK(policies[0].governor.empty());                 // missing file
}

TEST_CASE("missing cpufreq tree => empty, no crash") {
  const om::ProcfsRoot root("/nonexistent-proc-root", "/nonexistent-sys-root");
  CHECK(om::read_cpufreq(root).empty());
  CHECK(om::read_thermal_zones(root).empty());
  CHECK(om::read_thermal_cpu_soc(root).empty());
}

}  // namespace cpufreq

TEST_SUITE("thermal") {

TEST_CASE("real thermal zone parsed (x86_pkg_temp)") {
  const auto zones = om::read_thermal_zones(testutil::real_root());
  REQUIRE(zones.size() == 1);
  CHECK(zones[0].name == "thermal_zone0");
  CHECK(zones[0].type == "x86_pkg_temp");
  REQUIRE(zones[0].temp_celsius.has_value());
  CHECK(*zones[0].temp_celsius == doctest::Approx(32.0));
  // x86_pkg_temp contains neither "cpu" nor "soc" => filtered out of the
  // cpu/soc view on this host (filter works as specified).
  CHECK(om::read_thermal_cpu_soc(testutil::real_root()).empty());
}

TEST_CASE("cpu/soc filter: case-insensitive substring match") {
  CHECK(om::thermal_type_is_cpu_soc("cpu-thermal"));
  CHECK(om::thermal_type_is_cpu_soc("CPU-0"));
  CHECK(om::thermal_type_is_cpu_soc("soc_thermal"));
  CHECK(om::thermal_type_is_cpu_soc("SOC"));
  CHECK(om::thermal_type_is_cpu_soc("mtk-soc"));
  CHECK_FALSE(om::thermal_type_is_cpu_soc("battery"));
  CHECK_FALSE(om::thermal_type_is_cpu_soc("x86_pkg_temp"));
  CHECK_FALSE(om::thermal_type_is_cpu_soc(""));
  // "sc" alone must not match "soc".
  CHECK_FALSE(om::thermal_type_is_cpu_soc("sc"));
}

TEST_CASE("synthetic thermal tree: filter + missing/garbage/negative temps") {
  const auto all = om::read_thermal_zones(testutil::synth_root());
  REQUIRE(all.size() == 6);

  const auto cpu_soc = om::read_thermal_cpu_soc(testutil::synth_root());
  // zone0 cpu-thermal (45.0), zone1 SOC_Thermal (42.5), zone3 cpu-0-thermal
  // (no temp file => nullopt), zone5 soc-temp (-12.5). zone2 battery and
  // zone4 x86_pkg_temp are filtered out.
  REQUIRE(cpu_soc.size() == 4);
  CHECK(cpu_soc[0].name == "thermal_zone0");
  CHECK(*cpu_soc[0].temp_celsius == doctest::Approx(45.0));
  CHECK(cpu_soc[1].name == "thermal_zone1");
  CHECK(*cpu_soc[1].temp_celsius == doctest::Approx(42.5));
  CHECK(cpu_soc[2].name == "thermal_zone3");
  CHECK_FALSE(cpu_soc[2].temp_celsius.has_value());  // missing temp node
  CHECK(cpu_soc[3].name == "thermal_zone5");
  CHECK(*cpu_soc[3].temp_celsius == doctest::Approx(-12.5));

  // Garbage temp in zone4 (filtered out anyway): verify unfiltered view.
  auto z4 = std::find_if(all.begin(), all.end(),
                         [](const om::ThermalZone& z) { return z.name == "thermal_zone4"; });
  REQUIRE(z4 != all.end());
  CHECK_FALSE(z4->temp_celsius.has_value());
}

}  // namespace thermal

TEST_SUITE("delta primitives") {

TEST_CASE("counter_rate: normal, zero elapsed, NaN elapsed, reset") {
  CHECK(om::counter_rate(0, 100, 2.0).value_or(-1) == doctest::Approx(50.0));
  // A flat counter over positive elapsed is a valid 0/s rate.
  CHECK(om::counter_rate(100, 100, 1.0).has_value());
  CHECK(om::counter_rate(100, 100, 1.0).value_or(-1) == doctest::Approx(0.0));
  CHECK_FALSE(om::counter_rate(100, 200, 0.0).has_value());
  CHECK_FALSE(om::counter_rate(100, 200, -1.0).has_value());
  const double nan = std::nan("");
  CHECK_FALSE(om::counter_rate(100, 200, nan).has_value());
  CHECK_FALSE(om::counter_rate(200, 100, 1.0).has_value());  // reset
}

TEST_CASE("cpu_busy_pct: zero total delta => unavailable") {
  CpuJiffies j{};
  CHECK_FALSE(om::cpu_busy_pct(j, j).has_value());
}

}  // namespace delta primitives