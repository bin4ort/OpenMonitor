// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CoreDataSource tests (app/core_data_source.h): the frozen om::ui::
// IDataSource contract mapped onto the core collectors, driven
// deterministically with TickOnce() against the recorded fixtures (SPEC
// §4.4 injectable roots). Covers CPU/mem/net/proc mapping, delta semantics
// (rates only from the second sample), pid reuse, history linearization
// across the 300-sample ring wrap, Pause/Resume lifecycle, and a two-thread
// smoke test of the publication handoff.
//
// Build note: the host test target links om_core only (CMakeLists are
// frozen by the workstream rules), so the adapter implementation is pulled
// in textually here; om_core exports the Sampler/net/proc symbols this TU
// needs. No CMake change is required or allowed.

#include <doctest/doctest.h>

// Adapter implementation under test (see build note above).
#include "app/core_data_source.cpp"

#include <unistd.h>  // sysconf(_SC_CLK_TCK)

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/net.hpp"
#include "core/proc.hpp"
#include "test_util.hpp"

namespace fs = std::filesystem;

using om::app::CoreDataSource;

namespace {

// Temporary procfs/sysfs tree for multi-tick scenarios (committed fixtures
// are read-only). Removed on scope exit, even when a REQUIRE unwinds.
class TempProcfs {
 public:
  explicit TempProcfs(std::string name)
      : dir_(fs::temp_directory_path() /
             ("om_core_ds_" + name + "_" + std::to_string(NextId()))) {
    fs::create_directories(dir_);
  }
  TempProcfs(const TempProcfs&) = delete;
  TempProcfs& operator=(const TempProcfs&) = delete;
  ~TempProcfs() {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  // Both roots point at the temp tree: sysfs reads degrade (no sys subtree),
  // which is exactly the degradation the adapter must handle.
  om::ProcfsRoot root() const {
    return om::ProcfsRoot(dir_.string(), dir_.string());
  }
  const fs::path& path() const { return dir_; }

  void Write(const std::string& rel, std::string_view content) const {
    const fs::path p = dir_ / rel;
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
  }

 private:
  static std::atomic<unsigned>& Counter() {
    static std::atomic<unsigned> c{0};
    return c;
  }
  static unsigned NextId() { return Counter().fetch_add(1); }

  fs::path dir_;
};

// Poll pred() until true or timeout_ms elapses; returns the final pred().
template <typename Pred>
bool WaitUntil(Pred pred, int timeout_ms) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return pred();
}

// Minimal /proc/meminfo with the fields the adapter reads.
std::string MakeMeminfo(std::uint64_t total_kb, std::uint64_t available_kb) {
  std::ostringstream os;
  os << "MemTotal:       " << total_kb << " kB\n"
     << "MemFree:        1000000 kB\n"
     << "MemAvailable:   " << available_kb << " kB\n"
     << "SwapTotal:      0 kB\n"
     << "SwapFree:       0 kB\n";
  return os.str();
}

// One /proc/<pid>/stat line. Tokens after ")": state ppid pgrp session
// tty_nr tpgid flags minflt cminflt majflt cmajflt utime stime cutime
// cstime priority nice num_threads itrealvalue starttime ... — the parser
// needs utime (token 11), stime (12), threads (17), starttime (19).
std::string MakeStatLine(std::uint64_t pid, const std::string& comm,
                         const std::string& state, std::uint64_t utime,
                         std::uint64_t stime, std::uint64_t threads,
                         std::uint64_t starttime) {
  std::ostringstream os;
  os << pid << " (" << comm << ") " << state << " 1 " << pid << " " << pid
     << " 0 -1 4194304 0 0 0 0 " << utime << " " << stime << " 0 0 20 0 "
     << threads << " 0 " << starttime
     << " 1234567 999 18446744073709551615 1 0 0 0\n";
  return os.str();
}

double ClockHz() {
  const long hz = sysconf(_SC_CLK_TCK);
  return hz > 0 ? static_cast<double>(hz) : 100.0;
}

}  // namespace

TEST_SUITE("core_data_source") {

// ---------------------------------------------------------------------------
// Mapping against the recorded "real" capture (single first tick: raw values
// present, rates unavailable — the delta engines' first-tick semantics).
// ---------------------------------------------------------------------------
TEST_CASE("real capture maps onto the frozen contract") {
  CoreDataSource ds(testutil::real_root());
  ds.TickOnce(1.0);

  // --- MEM (instantaneous values; used = MemTotal - MemAvailable, SPEC §7)
  const om::ui::MemSample m = ds.GetMem();
  CHECK(m.total_mib == doctest::Approx(65730696.0 / 1024.0));
  CHECK(m.used_mib == doctest::Approx((65730696.0 - 60096888.0) / 1024.0));
  CHECK(m.available_mib == doctest::Approx(60096888.0 / 1024.0));
  CHECK(m.swap_total_mib == doctest::Approx(0.0));
  CHECK(m.swap_used_mib == doctest::Approx(0.0));
  CHECK_FALSE(m.zram_active);  // real/swaps is header-only

  // --- CPU
  const om::ui::CpuSample c = ds.GetCpu();
  CHECK(c.total_percent == doctest::Approx(-1.0));  // no baseline on first tick
  CHECK(c.load_1 == doctest::Approx(0.57));
  CHECK(c.load_5 == doctest::Approx(1.11));
  CHECK(c.load_15 == doctest::Approx(1.29));
  CHECK(c.max_freq_mhz == doctest::Approx(2900.0));  // policy0 scaling_max_freq
  CHECK(c.governor == "schedutil");
  // The real capture's only thermal zone is x86_pkg_temp — filtered out by
  // the SPEC §7 cpu/soc rule, so temperature is legitimately unavailable.
  CHECK(c.max_temp_c == doctest::Approx(-1.0));
  CHECK(ds.CoreCount() == 0);  // per-core data starts with the second tick

  // --- NET (lo excluded by default; first tick -> rates unavailable)
  const om::ui::NetSample n = ds.GetNet();
  REQUIRE(n.interfaces.size() == 1);
  CHECK(n.interfaces[0].name == "eth0");
  CHECK(n.interfaces[0].rx_bps == doctest::Approx(-1.0));
  CHECK(n.interfaces[0].tx_bps == doctest::Approx(-1.0));
  CHECK(n.interfaces[0].rx_bytes_total == 12103795816u);
  CHECK(n.interfaces[0].tx_bytes_total == 845071128u);
  CHECK(n.interfaces[0].rx_errors == 0u);
  CHECK(n.interfaces[0].rx_drops == 16645u);
  CHECK(n.interfaces[0].tx_errors == 0u);
  CHECK(n.interfaces[0].tx_drops == 0u);
  CHECK(n.tcp_established == 22);

  // --- PROC: the real fixture tree has no numeric pid directories.
  CHECK(ds.TopProcesses().empty());

  // --- Histories: one sample each, first-tick degradation preserved.
  REQUIRE(ds.CpuTotalHistory().size() == 1);
  CHECK(ds.CpuTotalHistory()[0] == doctest::Approx(-1.0));
  REQUIRE(ds.MemUsedHistory().size() == 1);
  // Percent of MemTotal (issue #9: the MEM graph is labelled "%").
  CHECK(ds.MemUsedHistory()[0] ==
        doctest::Approx((65730696.0 - 60096888.0) * 100.0 / 65730696.0));
  REQUIRE(ds.MemSwapHistory().size() == 1);
  CHECK(ds.MemSwapHistory()[0] == doctest::Approx(0.0));  // SwapTotal = 0
  REQUIRE(ds.NetRxHistory().size() == 1);
  CHECK(ds.NetRxHistory()[0] == doctest::Approx(-1.0));
  REQUIRE(ds.NetTxHistory().size() == 1);
  CHECK(ds.NetTxHistory()[0] == doctest::Approx(-1.0));
  CHECK(ds.CpuCoreHistory(0).empty());  // no per-core data yet
}

// ---------------------------------------------------------------------------
// CPU busy% must equal the jiffy delta between two stat samples, computed
// straight from the fixtures with the core primitives (collector parity).
// ---------------------------------------------------------------------------
TEST_CASE("cpu busy% is the jiffy delta between two stat samples") {
  const om::CpuStatSample a =
      om::parse_cpu_stat(testutil::require_fixture("real/stat_a"));
  const om::CpuStatSample b =
      om::parse_cpu_stat(testutil::require_fixture("real/stat_b"));
  REQUIRE(a.total.has_value());
  REQUIRE(b.total.has_value());
  const double expect_total = *om::cpu_busy_pct(*a.total, *b.total);

  // core0 busy% between the two samples, matched by core_id (as the engine).
  double expect_core0 = -1.0;
  for (const auto& cb : b.cores) {
    if (cb.core_id != 0) continue;
    for (const auto& ca : a.cores) {
      if (ca.core_id == 0) {
        expect_core0 = static_cast<double>(*om::cpu_busy_pct(ca.times, cb.times));
        break;
      }
    }
    break;
  }
  REQUIRE(expect_core0 >= 0.0);

  TempProcfs tmp("cpu_delta");
  tmp.Write("stat", testutil::require_fixture("real/stat_a"));
  CoreDataSource ds(tmp.root());
  ds.TickOnce(1.0);
  CHECK(ds.GetCpu().total_percent == doctest::Approx(-1.0));  // no baseline
  CHECK(ds.CoreCount() == 0);

  tmp.Write("stat", testutil::require_fixture("real/stat_b"));
  ds.TickOnce(1.0);
  CHECK(ds.GetCpu().total_percent == doctest::Approx(expect_total));
  CHECK(ds.CoreCount() == static_cast<int>(b.cores.size()));
  REQUIRE(ds.GetCpu().per_core_percent.size() == b.cores.size());
  CHECK(ds.GetCpu().per_core_percent[0] == doctest::Approx(expect_core0));

  // Histories: [-1 (first tick), computed].
  const std::span<const float> total_hist = ds.CpuTotalHistory();
  REQUIRE(total_hist.size() == 2);
  CHECK(total_hist[0] == doctest::Approx(-1.0));
  CHECK(total_hist[1] == doctest::Approx(expect_total));

  const std::span<const float> core0 = ds.CpuCoreHistory(0);
  REQUIRE(core0.size() == 2);
  CHECK(core0[0] == doctest::Approx(-1.0));
  CHECK(core0[1] == doctest::Approx(expect_core0));
  CHECK(ds.CpuCoreHistory(-1).empty());
  CHECK(ds.CpuCoreHistory(static_cast<int>(b.cores.size())).empty());
}

// ---------------------------------------------------------------------------
// NET rates from two net-dev fixture samples (dev_a -> dev_b over 2 s),
// plus interface appearance/disappearance and the tcp established count.
// ---------------------------------------------------------------------------
TEST_CASE("net rates come from two net-dev samples") {
  TempProcfs tmp("net_rates");
  tmp.Write("net/dev", testutil::require_fixture("synth/proc/net/dev_a"));
  tmp.Write("net/tcp",
            testutil::require_fixture("synth/proc/net/tcp_established"));
  CoreDataSource ds(tmp.root());

  // First tick: baseline only — all rates unavailable, totals present.
  ds.TickOnce(1.0);
  {
    const om::ui::NetSample n = ds.GetNet();
    REQUIRE(n.interfaces.size() == 2);  // dev_a: lo, eth0, wlan0 -> lo out
    CHECK(n.interfaces[0].name == "eth0");
    CHECK(n.interfaces[1].name == "wlan0");
    CHECK(n.interfaces[0].rx_bps == doctest::Approx(-1.0));
    CHECK(n.interfaces[0].tx_bps == doctest::Approx(-1.0));
    CHECK(n.interfaces[0].rx_bytes_total == 5000u);
    CHECK(n.interfaces[0].tx_bytes_total == 50000u);
    CHECK(n.interfaces[0].rx_errors == 1u);
    CHECK(n.interfaces[0].rx_drops == 2u);
    CHECK(n.interfaces[0].tx_errors == 7u);
    CHECK(n.interfaces[0].tx_drops == 8u);
    CHECK(n.tcp_established == 3);
    REQUIRE(ds.NetRxHistory().size() == 1);
    CHECK(ds.NetRxHistory()[0] == doctest::Approx(-1.0));  // no rates yet
  }

  // Second tick: dev_b — eth0 has a baseline (rates), wlan0 disappeared,
  // dummy0 is brand-new (no baseline -> unavailable rates).
  tmp.Write("net/dev", testutil::require_fixture("synth/proc/net/dev_b"));
  ds.TickOnce(2.0);
  {
    const om::ui::NetSample n = ds.GetNet();
    REQUIRE(n.interfaces.size() == 2);  // dev_b: lo, eth0, dummy0
    CHECK(n.interfaces[0].name == "eth0");
    CHECK(n.interfaces[1].name == "dummy0");
    // eth0: rx 5000->9000, tx 50000->70000 over 2.0 s.
    CHECK(n.interfaces[0].rx_bps == doctest::Approx(2000.0));
    CHECK(n.interfaces[0].tx_bps == doctest::Approx(10000.0));
    CHECK(n.interfaces[0].rx_bytes_total == 9000u);
    CHECK(n.interfaces[0].tx_bytes_total == 70000u);
    CHECK(n.interfaces[0].rx_errors == 1u);
    CHECK(n.interfaces[0].rx_drops == 2u);
    // dummy0: new interface — no baseline, rates unavailable.
    CHECK(n.interfaces[1].rx_bps == doctest::Approx(-1.0));
    CHECK(n.interfaces[1].tx_bps == doctest::Approx(-1.0));
    CHECK(n.interfaces[1].rx_bytes_total == 100u);
    CHECK(n.interfaces[1].tx_bytes_total == 200u);
    CHECK(n.tcp_established == 3);

    // Aggregate history: first tick unavailable, second = eth0's rates.
    const std::span<const float> rx = ds.NetRxHistory();
    REQUIRE(rx.size() == 2);
    CHECK(rx[0] == doctest::Approx(-1.0));
    CHECK(rx[1] == doctest::Approx(2000.0));
    const std::span<const float> tx = ds.NetTxHistory();
    REQUIRE(tx.size() == 2);
    CHECK(tx[0] == doctest::Approx(-1.0));
    CHECK(tx[1] == doctest::Approx(10000.0));
  }
}

// ---------------------------------------------------------------------------
// Loopback visibility toggle (SPEC §6 settings): lo appears only when the
// adapter is told to include it; file order is preserved.
// ---------------------------------------------------------------------------
TEST_CASE("loopback toggle controls lo visibility") {
  TempProcfs tmp("loopback");
  tmp.Write("net/dev", testutil::require_fixture("synth/proc/net/dev_a"));
  CoreDataSource ds(tmp.root());
  ds.TickOnce(1.0);
  CHECK(ds.GetNet().interfaces.size() == 2);  // eth0, wlan0 (lo excluded)

  ds.SetIncludeLoopback(true);
  CHECK(ds.IncludeLoopback());
  ds.TickOnce(1.0);
  const om::ui::NetSample n = ds.GetNet();
  REQUIRE(n.interfaces.size() == 3);
  CHECK(n.interfaces[0].name == "lo");  // dev_a file order: lo, eth0, wlan0
  CHECK(n.interfaces[1].name == "eth0");
  CHECK(n.interfaces[2].name == "wlan0");
}

// ---------------------------------------------------------------------------
// PROC rows from the mini-procfs fixture, first scan: field mapping,
// cmdline-vs-comm naming, and the skipped entries (no stat / malformed stat
// / non-pid dirs).
// ---------------------------------------------------------------------------
TEST_CASE("proc rows map ProcessRow onto ProcessSample") {
  const std::string proc_tree = testutil::fixture("proc_tree");
  CoreDataSource ds(om::ProcfsRoot(proc_tree, proc_tree));
  ds.TickOnce(1.0);  // first scan: no baseline -> cpu unavailable

  const std::span<const om::ui::ProcessSample> procs = ds.TopProcesses();
  // 4000 (no stat), 5000 (malformed stat), debug/ and self are skipped.
  REQUIRE(procs.size() == 3);
  // All cpu values unavailable -> pid tie-break order.
  CHECK(procs[0].pid == 1000);
  CHECK(procs[1].pid == 2000);
  CHECK(procs[2].pid == 3000);

  // 1000: cmdline first token wins; full status fields.
  CHECK(procs[0].name == "/system/bin/system_server");
  CHECK(procs[0].state == "S");
  CHECK(procs[0].cpu_percent == doctest::Approx(-1.0));
  CHECK(procs[0].rss_mib == doctest::Approx(123456.0 / 1024.0));
  CHECK(procs[0].threads == 12u);
  CHECK(procs[0].uid == 10001);

  // 2000: empty cmdline -> comm fallback (contains spaces and parentheses).
  CHECK(procs[1].name == "my app (dev)");
  CHECK(procs[1].state == "R");
  CHECK(procs[1].rss_mib == doctest::Approx(51200.0 / 1024.0));
  CHECK(procs[1].threads == 4u);
  CHECK(procs[1].uid == 20002);

  // 3000: cmdline first token.
  CHECK(procs[2].name == "/system/bin/surfaceflinger");
  CHECK(procs[2].state == "S");
  CHECK(procs[2].rss_mib == doctest::Approx(98765.0 / 1024.0));
  CHECK(procs[2].threads == 8u);
  CHECK(procs[2].uid == 1000);
}

// ---------------------------------------------------------------------------
// PROC second scan: (utime+stime) deltas produce CPU%, an unchanged process
// reports 0%, and a changed starttime (kernel pid reuse) resets to a new
// process with unavailable CPU%.
// ---------------------------------------------------------------------------
TEST_CASE("proc second scan: deltas and pid reuse") {
  TempProcfs tmp("proc_delta");
  // Rebuild the mini-procfs fixture in a writable tree (fixtures are
  // committed read-only data).
  tmp.Write("1000/stat", testutil::require_fixture("proc_tree/1000/stat"));
  tmp.Write("1000/status", testutil::require_fixture("proc_tree/1000/status"));
  tmp.Write("1000/cmdline", testutil::require_fixture("proc_tree/1000/cmdline"));
  tmp.Write("2000/stat", testutil::require_fixture("proc_tree/2000/stat"));
  tmp.Write("2000/status", testutil::require_fixture("proc_tree/2000/status"));
  tmp.Write("2000/cmdline", testutil::require_fixture("proc_tree/2000/cmdline"));
  tmp.Write("3000/stat", testutil::require_fixture("proc_tree/3000/stat"));
  tmp.Write("3000/status", testutil::require_fixture("proc_tree/3000/status"));
  tmp.Write("3000/cmdline", testutil::require_fixture("proc_tree/3000/cmdline"));

  CoreDataSource ds(tmp.root());
  ds.TickOnce(1.0);  // baseline

  // pid 1000: same starttime, advanced jiffies (500+200 -> 900+400).
  tmp.Write("1000/stat", MakeStatLine(1000, "system_server", "S", 900, 400, 12, 3000));
  // pid 2000: starttime changed -> kernel recycled the pid -> no delta.
  tmp.Write("2000/stat", MakeStatLine(2000, "my app (dev)", "R", 100, 50, 4, 9999));
  // pid 3000: untouched -> counters did not advance -> 0% (available).
  ds.TickOnce(2.0);

  const std::span<const om::ui::ProcessSample> procs = ds.TopProcesses();
  REQUIRE(procs.size() == 3);
  // Sorted by CPU% desc: 1000 (busy), 3000 (0%), 2000 (unavailable last).
  CHECK(procs[0].pid == 1000);
  CHECK(procs[1].pid == 3000);
  CHECK(procs[2].pid == 2000);

  const double hz = ClockHz();
  const double expect_1000 = 600.0 / (hz * 2.0) * 100.0;
  CHECK(procs[0].cpu_percent == doctest::Approx(expect_1000));
  CHECK(procs[1].cpu_percent == doctest::Approx(0.0));
  CHECK(procs[2].cpu_percent == doctest::Approx(-1.0));  // pid reuse -> new

  // Identity fields survive the rescan (comm fallback for the empty cmdline).
  CHECK(procs[0].name == "/system/bin/system_server");
  CHECK(procs[2].name == "my app (dev)");
  CHECK(procs[0].threads == 12u);
  CHECK(procs[2].uid == 20002);
}

// ---------------------------------------------------------------------------
// History linearization: 305 ticks (> kHistoryCapacity = 300) with a rising
// used-memory series. The core ring wraps; the published view must be
// contiguous oldest->newest holding the newest 300 samples (ticks 6..305).
// ---------------------------------------------------------------------------
TEST_CASE("histories linearize oldest->newest across the ring wrap") {
  TempProcfs tmp("hist_wrap");
  CoreDataSource ds(tmp.root());

  constexpr std::uint64_t kTotalKb = 65730696;
  for (int i = 1; i <= 305; ++i) {
    tmp.Write("meminfo",
              MakeMeminfo(kTotalKb,
                          60096888 - static_cast<std::uint64_t>(i) * 1000));
    ds.TickOnce(1.0);
  }

  const std::span<const float> hist = ds.MemUsedHistory();
  REQUIRE(hist.size() == om::kHistoryCapacity);
  for (size_t k = 0; k < hist.size(); ++k) {
    const int tick = static_cast<int>(k) + 6;  // ring holds ticks 6..305
    // Percent of MemTotal (issue #9): the MEM graph is labelled "%".
    const double expect =
        (static_cast<double>(kTotalKb) - (60096888.0 - tick * 1000.0)) *
        100.0 / static_cast<double>(kTotalKb);
    CHECK(hist[k] == doctest::Approx(expect));
  }
  // Strictly increasing => order is oldest->newest (a wrap would break it).
  for (size_t k = 1; k < hist.size(); ++k) {
    REQUIRE(hist[k] > hist[k - 1]);
  }

  // Every history is the same length; no-data series degrade to -1.
  REQUIRE(ds.CpuTotalHistory().size() == om::kHistoryCapacity);
  CHECK(ds.CpuTotalHistory()[0] == doctest::Approx(-1.0));
  REQUIRE(ds.NetRxHistory().size() == om::kHistoryCapacity);
  CHECK(ds.NetRxHistory()[299] == doctest::Approx(-1.0));
  REQUIRE(ds.NetTxHistory().size() == om::kHistoryCapacity);
  CHECK(ds.NetTxHistory()[299] == doctest::Approx(-1.0));
  REQUIRE(ds.MemSwapHistory().size() == om::kHistoryCapacity);
  CHECK(ds.MemSwapHistory()[0] == doctest::Approx(0.0));  // SwapTotal = 0
}

// ---------------------------------------------------------------------------
// MEM history units (issue #9): the MEM tab graph is labelled "%"
// (ui/tabs/tab_mem.cpp) and the placeholder data source has always published
// percent — CoreDataSource must publish RAM used and swap used as 0-100
// percent, not MiB. No swap device -> 0%; missing operands -> -1.
// ---------------------------------------------------------------------------
TEST_CASE("mem histories publish percent, not MiB") {
  TempProcfs tmp("mem_pct");
  // Total 1,000,000 kB; available 750,000 kB -> used 250,000 kB = 25%.
  // Swap total 4,000 kB, free 3,000 kB -> used 1,000 kB = 25%.
  tmp.Write("meminfo",
            "MemTotal:       1000000 kB\n"
            "MemFree:         500000 kB\n"
            "MemAvailable:    750000 kB\n"
            "SwapTotal:       4000 kB\n"
            "SwapFree:        3000 kB\n");
  CoreDataSource ds(tmp.root());
  ds.TickOnce(1.0);
  REQUIRE(ds.MemUsedHistory().size() == 1);
  CHECK(ds.MemUsedHistory()[0] == doctest::Approx(25.0));
  REQUIRE(ds.MemSwapHistory().size() == 1);
  CHECK(ds.MemSwapHistory()[0] == doctest::Approx(25.0));

  // No swap device (SwapTotal = 0): swap history is 0%, not -1.
  tmp.Write("meminfo",
            "MemTotal:       1000000 kB\n"
            "MemFree:         500000 kB\n"
            "MemAvailable:    750000 kB\n"
            "SwapTotal:          0 kB\n"
            "SwapFree:          0 kB\n");
  ds.TickOnce(1.0);
  REQUIRE(ds.MemSwapHistory().size() == 2);
  CHECK(ds.MemSwapHistory()[1] == doctest::Approx(0.0));

  // meminfo missing entirely: both histories degrade to -1 (SPEC §7).
  fs::remove(tmp.path() / "meminfo");
  ds.TickOnce(1.0);
  REQUIRE(ds.MemUsedHistory().size() == 3);
  REQUIRE(ds.MemSwapHistory().size() == 3);
  CHECK(ds.MemUsedHistory()[2] == doctest::Approx(-1.0));
  CHECK(ds.MemSwapHistory()[2] == doctest::Approx(-1.0));
}

// ---------------------------------------------------------------------------
// SPEC §7 degradation: an empty tree (nothing readable) yields the
// "unavailable" conventions everywhere — negative floats, empty spans —
// and never fabricates a value.
// ---------------------------------------------------------------------------
TEST_CASE("missing nodes degrade to unavailable, never fabricate") {
  TempProcfs tmp("degrade");  // empty tree
  CoreDataSource ds(tmp.root());
  ds.TickOnce(1.0);

  const om::ui::CpuSample c = ds.GetCpu();
  CHECK(c.total_percent == doctest::Approx(-1.0));
  CHECK(c.load_1 == doctest::Approx(-1.0));
  CHECK(c.load_5 == doctest::Approx(-1.0));
  CHECK(c.load_15 == doctest::Approx(-1.0));
  CHECK(c.max_freq_mhz == doctest::Approx(-1.0));
  CHECK(c.max_temp_c == doctest::Approx(-1.0));
  CHECK(c.governor.empty());
  CHECK(c.per_core_percent.empty());
  CHECK(ds.CoreCount() == 0);

  const om::ui::MemSample m = ds.GetMem();
  CHECK(m.total_mib == doctest::Approx(-1.0));
  CHECK(m.used_mib == doctest::Approx(-1.0));
  CHECK(m.available_mib == doctest::Approx(-1.0));
  CHECK(m.swap_total_mib == doctest::Approx(-1.0));
  CHECK(m.swap_used_mib == doctest::Approx(-1.0));
  CHECK_FALSE(m.zram_active);

  CHECK(ds.TopProcesses().empty());
  const om::ui::NetSample n = ds.GetNet();
  CHECK(n.interfaces.empty());
  CHECK(n.tcp_established == -1);

  REQUIRE(ds.CpuTotalHistory().size() == 1);
  CHECK(ds.CpuTotalHistory()[0] == doctest::Approx(-1.0));
  REQUIRE(ds.MemUsedHistory().size() == 1);
  CHECK(ds.MemUsedHistory()[0] == doctest::Approx(-1.0));
  REQUIRE(ds.MemSwapHistory().size() == 1);
  CHECK(ds.MemSwapHistory()[0] == doctest::Approx(-1.0));
  REQUIRE(ds.NetRxHistory().size() == 1);
  CHECK(ds.NetRxHistory()[0] == doctest::Approx(-1.0));
  REQUIRE(ds.NetTxHistory().size() == 1);
  CHECK(ds.NetTxHistory()[0] == doctest::Approx(-1.0));
}

// ---------------------------------------------------------------------------
// Getters before any sampling at all: the struct defaults would render as a
// fake "0%", so the adapter must report explicit unavailability instead.
// ---------------------------------------------------------------------------
TEST_CASE("getters before first tick report unavailable") {
  CoreDataSource ds(testutil::real_root());
  CHECK(ds.PublishedSequence() == 0);

  const om::ui::CpuSample c = ds.GetCpu();
  CHECK(c.total_percent == doctest::Approx(-1.0));
  CHECK(c.load_1 == doctest::Approx(-1.0));
  CHECK(c.per_core_percent.empty());

  const om::ui::MemSample m = ds.GetMem();
  CHECK(m.total_mib == doctest::Approx(-1.0));
  CHECK(m.used_mib == doctest::Approx(-1.0));

  CHECK(ds.TopProcesses().empty());
  CHECK(ds.GetNet().interfaces.empty());
  CHECK(ds.GetNet().tcp_established == -1);
  CHECK(ds.CpuTotalHistory().empty());
  CHECK(ds.CoreCount() == 0);
}

// ---------------------------------------------------------------------------
// Pause/Resume lifecycle (app/sampler_hooks.cpp drives this on
// APP_CMD_PAUSE/RESUME): while paused nothing is sampled (battery, SPEC
// §9); resume restarts with fresh first-tick semantics.
// ---------------------------------------------------------------------------
TEST_CASE("pause stops sampling; resume restarts it") {
  CoreDataSource ds(testutil::real_root(), 100);  // 100 ms = clamp floor
  ds.Start();
  REQUIRE(WaitUntil([&] { return ds.PublishedSequence() >= 2; }, 5000));

  ds.Pause();
  CHECK(ds.IsPaused());
  // Let any in-flight cycle drain (at most one completes after Pause).
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  const std::uint64_t seq_at_pause = ds.PublishedSequence();
  // > 2 intervals while paused: nothing may be sampled.
  std::this_thread::sleep_for(std::chrono::milliseconds(350));
  CHECK(ds.PublishedSequence() == seq_at_pause);

  ds.Resume();
  CHECK_FALSE(ds.IsPaused());
  REQUIRE(WaitUntil([&] { return ds.PublishedSequence() > seq_at_pause; },
                    5000));
}

// ---------------------------------------------------------------------------
// Refresh-interval clamping (same bounds as OmUiRedrawDelayMs) and lazy
// sampler-thread start on the first Update().
// ---------------------------------------------------------------------------
TEST_CASE("refresh interval clamps; first Update starts the sampler") {
  CoreDataSource ds(testutil::real_root(), 1);  // below the floor
  CHECK(ds.RefreshIntervalMs() == 100);
  ds.SetRefreshIntervalMs(99999);  // above the ceiling
  CHECK(ds.RefreshIntervalMs() == 10000);
  ds.SetRefreshIntervalMs(250);
  CHECK(ds.RefreshIntervalMs() == 250);

  CHECK(ds.PublishedSequence() == 0);  // no sampler thread yet
  ds.Update(0.016f);                   // first rendered frame starts sampling
  REQUIRE(WaitUntil([&] { return ds.PublishedSequence() >= 1; }, 5000));
}

// ---------------------------------------------------------------------------
// Threading smoke test: two threads hammer Update()+getters and
// getters-only (lazy latch) while the sampler thread publishes — the
// thread-local view latch must make use-after-free structurally impossible.
// Run under TSAN for the real guarantee (see report); crash-free is the
// host-suite bar.
// ---------------------------------------------------------------------------
TEST_CASE("two threads hammering Update and getters is crash-free") {
  CoreDataSource ds(testutil::real_root(), 100);
  std::atomic<bool> done{false};

  std::thread writer([&] {
    while (!done.load(std::memory_order_relaxed)) {
      ds.Update(0.016f);  // also starts the sampler thread (first call)
      (void)ds.GetCpu();
      (void)ds.GetMem();
      (void)ds.TopProcesses().size();
      (void)ds.GetNet().interfaces.size();
      (void)ds.CpuTotalHistory().size();
      (void)ds.CpuCoreHistory(0).size();
      (void)ds.MemUsedHistory().size();
      (void)ds.MemSwapHistory().size();
      (void)ds.NetRxHistory().size();
      (void)ds.NetTxHistory().size();
    }
  });
  std::thread reader([&] {
    while (!done.load(std::memory_order_relaxed)) {
      // No Update(): exercises the lazy per-thread latch path.
      (void)ds.GetCpu().total_percent;
      (void)ds.CoreCount();
      (void)ds.GetMem().total_mib;
      (void)ds.TopProcesses().size();
      (void)ds.GetNet().tcp_established;
      (void)ds.MemUsedHistory().size();
      (void)ds.NetRxHistory().size();
    }
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  done.store(true, std::memory_order_relaxed);
  writer.join();
  reader.join();
  CHECK(ds.PublishedSequence() > 0);  // the sampler thread ran
}

// ---------------------------------------------------------------------------
// App-shell lifecycle registry: the constructed instance is the active one;
// destruction unregisters only if still active.
// ---------------------------------------------------------------------------
TEST_CASE("active-instance registry tracks construction") {
  {
    CoreDataSource a(testutil::real_root());
    CHECK(om::app::GetActiveCoreDataSource() == &a);
    {
      CoreDataSource b(testutil::real_root());
      CHECK(om::app::GetActiveCoreDataSource() == &b);
    }
    // b destroyed while active -> registry cleared (a is not re-registered).
    CHECK(om::app::GetActiveCoreDataSource() == nullptr);
  }
  CHECK(om::app::GetActiveCoreDataSource() == nullptr);
}

}  // namespace core_data_source