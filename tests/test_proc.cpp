// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Tests for the process collector (core/proc.hpp): stat/status/cmdline
// parsing, /proc tree enumeration, CPU% deltas with pid-reuse detection,
// and the sort helpers. Fixture tree: tests/fixtures/proc_tree/ — a
// committed mini-procfs with normal pids, a comm containing spaces and
// parentheses, a vanished pid (dir without stat), and a malformed stat line.

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#include <unistd.h>

#include "core/om_core.hpp"
#include "core/proc.hpp"
#include "test_util.hpp"

namespace {

// Writes `contents` to `path` and restores the original bytes when the guard
// goes out of scope. doctest REQUIRE failures unwind via exceptions, so the
// fixture tree is never left dirty even if an assertion aborts mid-test.
class ScopedFixtureWrite {
 public:
  ScopedFixtureWrite(std::string path, std::string contents)
      : path_(std::move(path)) {
    std::ifstream in(path_, std::ios::binary);
    original_.assign(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
    std::ofstream out(path_, std::ios::binary | std::ios::trunc);
    out << contents;
  }
  ScopedFixtureWrite(const ScopedFixtureWrite&) = delete;
  ScopedFixtureWrite& operator=(const ScopedFixtureWrite&) = delete;
  ~ScopedFixtureWrite() {
    std::ofstream out(path_, std::ios::binary | std::ios::trunc);
    out << original_;
  }

 private:
  std::string path_;
  std::string original_;
};

const om::ProcessRow* find_row(const std::vector<om::ProcessRow>& rows,
                               std::uint64_t pid) {
  for (const auto& row : rows) {
    if (row.pid == pid) return &row;
  }
  return nullptr;
}

double clock_hz() {
  return static_cast<double>(sysconf(_SC_CLK_TCK));
}

om::ProcessRow make_row(std::uint64_t pid, std::optional<double> cpu_pct,
                        std::optional<std::uint64_t> rss_kb) {
  om::ProcessRow row;
  row.pid = pid;
  row.cpu_pct = cpu_pct;
  row.rss_kb = rss_kb;
  return row;
}

}  // namespace

// ---------------------------------------------------------------------------
// /proc/<pid>/stat parsing
// ---------------------------------------------------------------------------

TEST_SUITE("proc stat parsing") {

TEST_CASE("parses a realistic stat line") {
  const auto stat =
      om::parse_proc_stat(testutil::require_fixture("proc_tree/1000/stat"));
  REQUIRE(stat.has_value());
  CHECK(stat->pid == 1000);
  CHECK(stat->comm == "system_server");
  CHECK(stat->state == "S");
  CHECK(stat->utime == 500);
  CHECK(stat->stime == 200);
  CHECK(stat->threads == 12);
  CHECK(stat->starttime == 3000);
}

TEST_CASE("comm may contain spaces and parentheses") {
  // The comm field is everything between the FIRST '(' and the LAST ')'.
  const auto stat = om::parse_proc_stat(
      "2000 (my app (dev)) R 1 2000 2000 0 -1 4128768 4321 0 1 0 100 50 0 0 "
      "20 0 4 0 4000 1234567 512");
  REQUIRE(stat.has_value());
  CHECK(stat->pid == 2000);
  CHECK(stat->comm == "my app (dev)");
  CHECK(stat->state == "R");
  CHECK(stat->utime == 100);
  CHECK(stat->stime == 50);
  CHECK(stat->threads == 4);
  CHECK(stat->starttime == 4000);
}

TEST_CASE("malformed stat lines are rejected, not fatal") {
  CHECK_FALSE(om::parse_proc_stat("").has_value());
  CHECK_FALSE(om::parse_proc_stat("   ").has_value());
  // No parenthesized comm at all.
  CHECK_FALSE(om::parse_proc_stat("not a stat line at all").has_value());
  // Unbalanced parens.
  CHECK_FALSE(om::parse_proc_stat("5000 (truncated").has_value());
  // Non-numeric pid.
  CHECK_FALSE(
      om::parse_proc_stat("abc (comm) S 1 1 1 0 -1 0 0 0 0 0 1 1 0 0 20 0 1 0 1 x")
          .has_value());
  // Truncated: fewer than 20 fields after comm.
  CHECK_FALSE(om::parse_proc_stat("1 (comm) S 1 1 1").has_value());
  // Non-numeric utime.
  CHECK_FALSE(om::parse_proc_stat(
                   "1 (comm) S 1 1 1 0 -1 0 0 0 0 0 x 1 0 0 20 0 1 0 1")
                   .has_value());
}

}  // suite proc stat parsing

// ---------------------------------------------------------------------------
// /proc/<pid>/status parsing
// ---------------------------------------------------------------------------

TEST_SUITE("proc status parsing") {

TEST_CASE("extracts VmRSS and real Uid") {
  const auto status =
      om::parse_proc_status(testutil::require_fixture("proc_tree/1000/status"));
  REQUIRE(status.rss_kb.has_value());
  CHECK(*status.rss_kb == 123456);
  REQUIRE(status.uid.has_value());
  CHECK(*status.uid == 10001u);
}

TEST_CASE("missing or invalid keys degrade to nullopt") {
  const auto empty = om::parse_proc_status("");
  CHECK_FALSE(empty.rss_kb.has_value());
  CHECK_FALSE(empty.uid.has_value());

  const auto partial = om::parse_proc_status(
      "Name:\tsomething\nVmRSS:\t  4242 kB\nThreads:\t3\n");
  REQUIRE(partial.rss_kb.has_value());
  CHECK(*partial.rss_kb == 4242);
  CHECK_FALSE(partial.uid.has_value());

  const auto garbage = om::parse_proc_status("VmRSS:\tnot-a-number kB\n");
  CHECK_FALSE(garbage.rss_kb.has_value());
}

}  // suite proc status parsing

// ---------------------------------------------------------------------------
// /proc/<pid>/cmdline parsing
// ---------------------------------------------------------------------------

TEST_SUITE("cmdline parsing") {

TEST_CASE("first NUL-separated token is the display name") {
  const auto name = om::parse_cmdline_first("/system/bin/app\0--flag=1\0");
  REQUIRE(name.has_value());
  CHECK(*name == "/system/bin/app");
}

TEST_CASE("empty or blank cmdline yields nullopt (caller falls back to comm)") {
  CHECK_FALSE(om::parse_cmdline_first("").has_value());
  CHECK_FALSE(om::parse_cmdline_first("\0").has_value());
  CHECK_FALSE(om::parse_cmdline_first("   \0").has_value());
}

TEST_CASE("single token without NUL terminator works") {
  const auto name = om::parse_cmdline_first("/system/bin/surfaceflinger");
  REQUIRE(name.has_value());
  CHECK(*name == "/system/bin/surfaceflinger");
}

}  // suite cmdline parsing

// ---------------------------------------------------------------------------
// ProcessScanner over the fixture tree
// ---------------------------------------------------------------------------

TEST_SUITE("process scanner") {

TEST_CASE("enumerates numeric pid dirs only; first scan has no CPU%") {
  om::ProcessScanner scanner{
      om::ProcfsRoot{testutil::fixture("proc_tree")}};
  const auto rows = scanner.scan(1.0);

  REQUIRE(rows.size() == 3);
  CHECK(find_row(rows, 1000) != nullptr);
  CHECK(find_row(rows, 2000) != nullptr);
  CHECK(find_row(rows, 3000) != nullptr);
  // 4000: directory exists but the process is gone (no stat) -> skipped.
  CHECK(find_row(rows, 4000) == nullptr);
  // 5000: malformed stat line -> skipped, others unaffected.
  CHECK(find_row(rows, 5000) == nullptr);
  // Non-numeric entries ("self" file, "debug" dir) are never pids.
  for (const auto& row : rows) {
    CHECK_FALSE(row.cpu_pct.has_value());  // first scan: no delta possible
  }
}

TEST_CASE("row fields come from stat, status and cmdline") {
  om::ProcessScanner scanner{
      om::ProcfsRoot{testutil::fixture("proc_tree")}};
  const auto rows = scanner.scan(1.0);

  const auto* r1000 = find_row(rows, 1000);
  REQUIRE(r1000 != nullptr);
  CHECK(r1000->name == "/system/bin/system_server");  // first cmdline token
  CHECK(r1000->state == "S");
  REQUIRE(r1000->rss_kb.has_value());
  CHECK(*r1000->rss_kb == 123456);
  REQUIRE(r1000->uid.has_value());
  CHECK(*r1000->uid == 10001u);
  CHECK(r1000->threads == 12);

  const auto* r2000 = find_row(rows, 2000);
  REQUIRE(r2000 != nullptr);
  // Empty cmdline -> comm fallback; comm contains spaces AND parentheses.
  CHECK(r2000->name == "my app (dev)");
  CHECK(r2000->state == "R");
  CHECK(r2000->threads == 4);

  const auto* r3000 = find_row(rows, 3000);
  REQUIRE(r3000 != nullptr);
  CHECK(r3000->name == "/system/bin/surfaceflinger");
  CHECK(r3000->state == "S");
}

TEST_CASE("CPU% from utime+stime deltas; recycled pids get no delta") {
  om::ProcessScanner scanner{
      om::ProcfsRoot{testutil::fixture("proc_tree")}};
  const auto first = scanner.scan(1.0);
  REQUIRE(first.size() == 3);

  // pid 1000: same starttime, utime 500->900 and stime 200->400 (+600 ticks).
  const ScopedFixtureWrite w1000(
      testutil::fixture("proc_tree/1000/stat"),
      "1000 (system_server) S 1 1000 1000 0 -1 1077936128 8500 0 5 1 900 400 "
      "0 0 20 0 12 0 3000 7967373312 30864 18446744073709551615 1 0 0 0 0 0 0 "
      "0 0 0 0 0 17 5 0 0 0 0 0\n");
  // pid 2000: SAME pid, DIFFERENT starttime -> recycled by the kernel.
  const ScopedFixtureWrite w2000(
      testutil::fixture("proc_tree/2000/stat"),
      "2000 (my app (dev)) R 1 2000 2000 0 -1 4128768 4321 0 1 0 150 80 0 0 20 "
      "0 4 0 4777 1234567 512 18446744073709551615 1 0 0 0 0 0 0 0 0 0 0 0 17 "
      "1 0 0 0 0 0\n");

  const auto second = scanner.scan(3.0);
  REQUIRE(second.size() == 3);

  const auto* r1000 = find_row(second, 1000);
  REQUIRE(r1000 != nullptr);
  // 600 ticks over 3 s at the system jiffy rate -> pct of one core.
  REQUIRE(r1000->cpu_pct.has_value());
  CHECK(*r1000->cpu_pct ==
        doctest::Approx(600.0 / (clock_hz() * 3.0) * 100.0));

  // Recycled pid: starttime changed -> treated as a new process, no delta.
  const auto* r2000 = find_row(second, 2000);
  REQUIRE(r2000 != nullptr);
  CHECK_FALSE(r2000->cpu_pct.has_value());

  // Unchanged counters over positive elapsed: valid flat 0% (no delta).
  const auto* r3000 = find_row(second, 3000);
  REQUIRE(r3000 != nullptr);
  REQUIRE(r3000->cpu_pct.has_value());
  CHECK(*r3000->cpu_pct == doctest::Approx(0.0));
}

TEST_CASE("CPU% unavailable for non-positive or non-finite elapsed") {
  om::ProcessScanner scanner{
      om::ProcfsRoot{testutil::fixture("proc_tree")}};
  const auto primed = scanner.scan(1.0);
  REQUIRE(primed.size() == 3);

  const auto zero = scanner.scan(0.0);
  for (const auto& row : zero) CHECK_FALSE(row.cpu_pct.has_value());

  const auto negative = scanner.scan(-2.0);
  for (const auto& row : negative) CHECK_FALSE(row.cpu_pct.has_value());

  const auto nan =
      scanner.scan(std::numeric_limits<double>::quiet_NaN());
  for (const auto& row : nan) CHECK_FALSE(row.cpu_pct.has_value());
}

TEST_CASE("reset() makes the next scan behave like a first scan") {
  om::ProcessScanner scanner{om::ProcfsRoot{testutil::fixture("proc_tree")}};
  REQUIRE(scanner.scan(1.0).size() == 3);
  scanner.reset();
  const auto rows = scanner.scan(1.0);
  REQUIRE(rows.size() == 3);
  for (const auto& row : rows) CHECK_FALSE(row.cpu_pct.has_value());
}

TEST_CASE("missing root yields an empty scan and never throws") {
  om::ProcessScanner scanner{om::ProcfsRoot{"/om/test/no/such/procfs"}};
  const auto rows = scanner.scan(1.0);
  CHECK(rows.empty());
}

}  // suite process scanner

// ---------------------------------------------------------------------------
// Sort helpers
// ---------------------------------------------------------------------------

TEST_SUITE("process sort helpers") {

TEST_CASE("by CPU: descending, unavailable last, pid tie-break") {
  std::vector<om::ProcessRow> rows = {
      make_row(5, 30.0, std::nullopt),
      make_row(1, std::nullopt, std::nullopt),
      make_row(3, 80.0, std::nullopt),
      make_row(7, 30.0, std::nullopt),
      make_row(2, std::nullopt, std::nullopt),
  };
  om::sort_processes_by_cpu(rows);
  REQUIRE(rows.size() == 5);
  CHECK(rows[0].pid == 3);  // 80%
  CHECK(rows[1].pid == 5);  // 30%, lower pid first
  CHECK(rows[2].pid == 7);  // 30%
  CHECK(rows[3].pid == 1);  // nullopt last, pid order
  CHECK(rows[4].pid == 2);
}

TEST_CASE("by RSS: descending, unavailable last, pid tie-break") {
  std::vector<om::ProcessRow> rows = {
      make_row(5, std::nullopt, 100),
      make_row(1, std::nullopt, std::nullopt),
      make_row(3, std::nullopt, 900),
      make_row(7, std::nullopt, 100),
      make_row(2, std::nullopt, 500),
  };
  om::sort_processes_by_rss(rows);
  REQUIRE(rows.size() == 5);
  CHECK(rows[0].pid == 3);  // 900 kB
  CHECK(rows[1].pid == 2);  // 500 kB
  CHECK(rows[2].pid == 5);  // 100 kB, lower pid first
  CHECK(rows[3].pid == 7);  // 100 kB
  CHECK(rows[4].pid == 1);  // nullopt last
}

}  // suite process sort helpers
