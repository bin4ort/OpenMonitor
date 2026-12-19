// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Memory collectors: /proc/meminfo (incl. the §7 used-memory convention),
// /proc/vmstat, /proc/swaps, /proc/uptime. Real fixtures + synthetic edge
// cases (missing keys, empty files, garbage values).

#include <doctest/doctest.h>

#include "core/om_core.hpp"
#include "test_util.hpp"

TEST_SUITE("meminfo") {

TEST_CASE("real /proc/meminfo: all §7 keys present, sane values") {
  const auto m = om::read_meminfo(testutil::real_root());
  REQUIRE(m.ok);
  REQUIRE(m.mem_total_kb.has_value());
  REQUIRE(m.mem_free_kb.has_value());
  REQUIRE(m.mem_available_kb.has_value());
  REQUIRE(m.buffers_kb.has_value());
  REQUIRE(m.cached_kb.has_value());
  REQUIRE(m.sreclaimable_kb.has_value());
  REQUIRE(m.shmem_kb.has_value());
  REQUIRE(m.committed_as_kb.has_value());
  REQUIRE(m.swap_total_kb.has_value());
  REQUIRE(m.swap_free_kb.has_value());

  CHECK(*m.mem_total_kb > 0);
  CHECK(*m.mem_free_kb > 0);
  CHECK(*m.mem_available_kb > 0);
  // Kernel invariant on a healthy system.
  CHECK(*m.mem_available_kb >= *m.mem_free_kb);
  CHECK(*m.swap_free_kb <= *m.swap_total_kb);

  // §7 convention: used = MemTotal - MemAvailable.
  const auto used = m.used_kb();
  REQUIRE(used.has_value());
  CHECK(*used == *m.mem_total_kb - *m.mem_available_kb);
}

TEST_CASE("used_kb: MemTotal - MemAvailable; missing operand => unavailable") {
  om::MemInfo m;
  m.mem_total_kb = 1000;
  m.mem_available_kb = 400;
  REQUIRE(m.used_kb().has_value());
  CHECK(*m.used_kb() == 600);

  // Missing MemAvailable (old kernel): used must be unavailable, not a guess.
  m.mem_available_kb.reset();
  CHECK_FALSE(m.used_kb().has_value());

  // Missing MemTotal: also unavailable.
  m.mem_total_kb.reset();
  m.mem_available_kb = 400;
  CHECK_FALSE(m.used_kb().has_value());

  // Degenerate (available > total, shouldn't happen): clamp to 0, never wrap.
  m.mem_total_kb = 100;
  m.mem_available_kb = 400;
  REQUIRE(m.used_kb().has_value());
  CHECK(*m.used_kb() == 0);
}

TEST_CASE("partial meminfo: only present keys parsed, rest unavailable") {
  const auto m = om::parse_meminfo(
      testutil::require_fixture("synth/proc/meminfo_partial"));
  REQUIRE(m.ok);
  REQUIRE(m.mem_total_kb.has_value());
  CHECK(*m.mem_total_kb == 8192);
  REQUIRE(m.mem_free_kb.has_value());
  CHECK(*m.mem_free_kb == 2048);
  REQUIRE(m.swap_total_kb.has_value());
  CHECK(*m.swap_total_kb == 0);
  // Keys absent from the file stay nullopt.
  CHECK_FALSE(m.mem_available_kb.has_value());
  CHECK_FALSE(m.buffers_kb.has_value());
  CHECK_FALSE(m.cached_kb.has_value());
  CHECK_FALSE(m.sreclaimable_kb.has_value());
  CHECK_FALSE(m.shmem_kb.has_value());
  CHECK_FALSE(m.committed_as_kb.has_value());
  CHECK_FALSE(m.swap_free_kb.has_value());
  // used needs MemAvailable => unavailable here.
  CHECK_FALSE(m.used_kb().has_value());
}

TEST_CASE("empty meminfo => unavailable, no crash") {
  const auto m = om::parse_meminfo(testutil::require_fixture("synth/proc/meminfo_empty"));
  CHECK_FALSE(m.ok);
  CHECK_FALSE(m.mem_total_kb.has_value());
  CHECK_FALSE(m.used_kb().has_value());
}

TEST_CASE("garbage meminfo values => those keys unavailable, others fine") {
  const auto m = om::parse_meminfo(
      testutil::require_fixture("synth/proc/meminfo_garbage"));
  // "MemTotal: abc", "MemFree:" (no value), "Committed_AS: -5" are junk;
  // "Cached: 123" and "MemAvailable: 4096" are valid.
  CHECK_FALSE(m.mem_total_kb.has_value());
  CHECK_FALSE(m.mem_free_kb.has_value());
  CHECK_FALSE(m.committed_as_kb.has_value());
  REQUIRE(m.cached_kb.has_value());
  CHECK(*m.cached_kb == 123);
  REQUIRE(m.mem_available_kb.has_value());
  CHECK(*m.mem_available_kb == 4096);
  // ok requires at least one anchor key; MemAvailable counts.
  CHECK(m.ok);
}

TEST_CASE("missing meminfo file => unavailable (reader level)") {
  const om::ProcfsRoot root("/nonexistent-proc", "/nonexistent-sys");
  const auto m = om::read_meminfo(root);
  CHECK_FALSE(m.ok);
  CHECK_FALSE(m.mem_total_kb.has_value());
  CHECK_FALSE(m.used_kb().has_value());
}

}  // namespace meminfo

TEST_SUITE("vmstat") {

TEST_CASE("real /proc/vmstat: paging + swap counters present") {
  const auto v = om::read_vmstat(testutil::real_root());
  REQUIRE(v.ok);
  REQUIRE(v.pgpgin.has_value());
  REQUIRE(v.pgpgout.has_value());
  REQUIRE(v.pswpin.has_value());
  REQUIRE(v.pswpout.has_value());
  REQUIRE(v.pgfault.has_value());
  REQUIRE(v.pgmajfault.has_value());
  CHECK(*v.pgpgin > 0);
  CHECK(*v.pgpgout > 0);
  // This host has no swap configured: pswp counters are zero but present.
  CHECK(*v.pswpin == 0);
  CHECK(*v.pswpout == 0);
}

TEST_CASE("partial vmstat: present keys parsed, garbage value skipped") {
  const auto v = om::parse_vmstat(
      testutil::require_fixture("synth/proc/vmstat_partial"));
  REQUIRE(v.ok);
  REQUIRE(v.pgpgin.has_value());
  CHECK(*v.pgpgin == 12345);
  CHECK_FALSE(v.pgpgout.has_value());  // "notanumber"
  REQUIRE(v.pswpin.has_value());
  CHECK(*v.pswpin == 0);
  CHECK_FALSE(v.pgfault.has_value());  // absent
}

TEST_CASE("empty vmstat => unavailable") {
  const auto v = om::parse_vmstat(testutil::require_fixture("synth/proc/vmstat_empty"));
  CHECK_FALSE(v.ok);
  CHECK_FALSE(v.pgpgin.has_value());
}

TEST_CASE("missing vmstat file => unavailable (reader level)") {
  const om::ProcfsRoot root("/nonexistent-proc", "/nonexistent-sys");
  CHECK_FALSE(om::read_vmstat(root).ok);
}

}  // namespace vmstat

TEST_SUITE("swaps") {

TEST_CASE("real /proc/swaps: header-only on this host => empty list, no crash") {
  const auto s = om::read_swaps(testutil::real_root());
  CHECK(s.empty());  // captured from a swapless host; parser still exercised
}

TEST_CASE("swap rows parsed: size/used/priority, malformed rows skipped") {
  const auto s = om::parse_swaps(
      testutil::require_fixture("synth/proc/swaps_rows"));
  // zram0 (valid), swapfile (valid), "broken row" (too few fields, skipped),
  // zram1 (valid size, garbage used => used unavailable but device kept).
  REQUIRE(s.size() == 3);

  CHECK(s[0].filename == "/dev/block/zram0");
  CHECK(s[0].type == "partition");
  REQUIRE(s[0].size_kb.has_value());
  CHECK(*s[0].size_kb == 393212);
  REQUIRE(s[0].used_kb.has_value());
  CHECK(*s[0].used_kb == 393212);
  REQUIRE(s[0].priority.has_value());
  CHECK(*s[0].priority == -2);

  CHECK(s[1].filename == "/swapfile");
  CHECK(s[1].type == "file");
  REQUIRE(s[1].size_kb.has_value());
  CHECK(*s[1].size_kb == 1048576);
  REQUIRE(s[1].used_kb.has_value());
  CHECK(*s[1].used_kb == 0);
  REQUIRE(s[1].priority.has_value());
  CHECK(*s[1].priority == -2);

  CHECK(s[2].filename == "/dev/block/zram1");
  REQUIRE(s[2].size_kb.has_value());
  CHECK(*s[2].size_kb == 524288);
  CHECK_FALSE(s[2].used_kb.has_value());  // "junk"
  REQUIRE(s[2].priority.has_value());
  CHECK(*s[2].priority == -2);
}

TEST_CASE("header-only swaps => empty list") {
  const auto s = om::parse_swaps(
      testutil::require_fixture("synth/proc/swaps_header_only"));
  CHECK(s.empty());
}

TEST_CASE("garbage swaps content => empty list, no crash") {
  const auto s = om::parse_swaps(
      testutil::require_fixture("synth/proc/swaps_garbage"));
  CHECK(s.empty());
}

TEST_CASE("missing swaps file => empty (reader level)") {
  const om::ProcfsRoot root("/nonexistent-proc", "/nonexistent-sys");
  CHECK(om::read_swaps(root).empty());
}

}  // namespace swaps

TEST_SUITE("uptime") {

TEST_CASE("real /proc/uptime") {
  const auto u = om::read_uptime(testutil::real_root());
  REQUIRE(u.has_value());
  CHECK(*u > 0.0);
  CHECK(*u < 1.0e9);  // sanity: < ~31 years
}

TEST_CASE("garbage uptime => nullopt") {
  CHECK_FALSE(om::parse_uptime(testutil::require_fixture("synth/proc/uptime_garbage")).has_value());
  CHECK_FALSE(om::parse_uptime("").has_value());
}

TEST_CASE("uptime with leading whitespace parses") {
  const auto u = om::parse_uptime(
      testutil::require_fixture("synth/proc/uptime_ok.txt"));
  REQUIRE(u.has_value());
  CHECK(*u == doctest::Approx(1234.56));
}

TEST_CASE("missing uptime file => nullopt (reader level)") {
  const om::ProcfsRoot root("/nonexistent-proc", "/nonexistent-sys");
  CHECK_FALSE(om::read_uptime(root).has_value());
}

}  // namespace uptime