// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// GPU/NPU foundation collector tests (core/gpu_npu.h): classification
// heuristic + unit conversion boundaries, and read_gpu_npu() against
// synthetic sysfs trees — full/partial/garbage devfreq entries, kgsl vendor
// probe (busy %, frequency, per-pid memory), Mali platform fallback and the
// honest empty state when nothing is exposed (SPEC §7: degrade, never
// fabricate).

#include <doctest/doctest.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "core/gpu_npu.h"
#include "core/om_core.hpp"

namespace fs = std::filesystem;

namespace {

// Temporary sysfs tree (removed on scope exit, even when a REQUIRE unwinds).
// Both ProcfsRoot paths point at it; sysfs nodes are written WITHOUT a "sys/"
// prefix because ProcfsRoot(proc, sys) already joins onto each root. The kgsl
// per-pid scan reads class/kgsl/kgsl/proc (driver-internal), not the procfs
// root, so no proc subtree is needed here.
class TempSysfs {
 public:
  explicit TempSysfs(std::string name)
      : dir_(fs::temp_directory_path() /
             ("om_gpu_npu_" + name + "_" + std::to_string(NextId()))) {
    fs::create_directories(dir_);
  }
  TempSysfs(const TempSysfs&) = delete;
  TempSysfs& operator=(const TempSysfs&) = delete;
  ~TempSysfs() {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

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

// Find one entry by name; fail the test case when absent.
const om::DevfreqEntry& FindEntry(const std::vector<om::DevfreqEntry>& entries,
                                  std::string_view name) {
  for (const om::DevfreqEntry& e : entries) {
    if (e.name == name) return e;
  }
  FAIL_CHECK("no devfreq entry named '", name, "'");
  static const om::DevfreqEntry kInvalid{};
  return kInvalid;
}

} // namespace

TEST_SUITE("gpu_npu") {

TEST_CASE("classification: documented tokens win, order is deterministic") {
  using om::DevfreqClass;
  // GPU tokens.
  CHECK(om::classify_devfreq_name("17000000.qcom,kgsl-3d0") == DevfreqClass::Gpu);
  CHECK(om::classify_devfreq_name("gpu0") == DevfreqClass::Gpu);
  CHECK(om::classify_devfreq_name("adreno") == DevfreqClass::Gpu);
  CHECK(om::classify_devfreq_name("mali") == DevfreqClass::Gpu);
  CHECK(om::classify_devfreq_name("pvr") == DevfreqClass::Gpu);
  // Case-insensitive.
  CHECK(om::classify_devfreq_name("KGSL-3D0") == DevfreqClass::Gpu);
  CHECK(om::classify_devfreq_name("Mali0") == DevfreqClass::Gpu);
  // NPU tokens.
  CHECK(om::classify_devfreq_name("npu") == DevfreqClass::Npu);
  CHECK(om::classify_devfreq_name("18000000.qcom,npu") == DevfreqClass::Npu);
  CHECK(om::classify_devfreq_name("TPU0") == DevfreqClass::Npu);
  // DDR tokens.
  CHECK(om::classify_devfreq_name("ddr") == DevfreqClass::Ddr);
  CHECK(om::classify_devfreq_name("dmc") == DevfreqClass::Ddr);
  CHECK(om::classify_devfreq_name("mem") == DevfreqClass::Ddr);
  // CPU token.
  CHECK(om::classify_devfreq_name("cpu0") == DevfreqClass::Cpu);
  // No match / empty -> Other.
  CHECK(om::classify_devfreq_name("") == DevfreqClass::Other);
  CHECK(om::classify_devfreq_name("something_else") == DevfreqClass::Other);

  // Order: gpu before npu/ddr/cpu; npu before ddr/cpu; ddr before cpu.
  CHECK(om::classify_devfreq_name("gpu_npu_thing") == DevfreqClass::Gpu);
  CHECK(om::classify_devfreq_name("npu_ddr_thing") == DevfreqClass::Npu);
  CHECK(om::classify_devfreq_name("ddr_cpu_thing") == DevfreqClass::Ddr);
  CHECK(om::classify_devfreq_name("mem_cpu_thing") == DevfreqClass::Ddr);

  CHECK(om::devfreq_class_name(DevfreqClass::Gpu) == "gpu");
  CHECK(om::devfreq_class_name(DevfreqClass::Npu) == "npu");
  CHECK(om::devfreq_class_name(DevfreqClass::Ddr) == "ddr");
  CHECK(om::devfreq_class_name(DevfreqClass::Cpu) == "cpu");
  CHECK(om::devfreq_class_name(DevfreqClass::Other) == "other");
}

TEST_CASE("unit heuristic: Hz vs kHz boundary and plausibility band") {
  // >= 5e6 treated as Hz; below that, kHz.
  CHECK(om::devfreq_raw_to_mhz(5000000ULL).value_or(-1.0f) == 5.0f);
  CHECK(om::devfreq_raw_to_mhz(4999999ULL).value_or(-1.0f) == 4999.999f);
  // Typical real values.
  CHECK(om::devfreq_raw_to_mhz(427000000ULL).value_or(-1.0f) == 427.0f);   // Hz
  CHECK(om::devfreq_raw_to_mhz(261000ULL).value_or(-1.0f) == 261.0f);      // kHz
  // Rejected: zero and out-of-band results (never fabricate a number).
  CHECK_FALSE(om::devfreq_raw_to_mhz(0ULL).has_value());
  CHECK_FALSE(om::devfreq_raw_to_mhz(11000000000ULL).has_value()); // 11 GHz
  CHECK(om::devfreq_raw_to_mhz(10000000000ULL).has_value());       // exactly 10 GHz
}

TEST_CASE("empty tree: honest empty scan, no crash") {
  TempSysfs t("empty");
  const om::GpuNpuScan scan = om::read_gpu_npu(t.root());
  CHECK_FALSE(scan.devfreq_present);
  CHECK(scan.entries.empty());
  CHECK_FALSE(scan.vendor.kgsl_present);
  CHECK_FALSE(scan.vendor.busy_percent.has_value());
  CHECK_FALSE(scan.vendor.gpu_freq_raw.has_value());
  CHECK_FALSE(scan.vendor.mali_present);
  CHECK(scan.vendor.proc_mem.empty());
}

TEST_CASE("devfreq class scan: full entry parses every node") {
  TempSysfs t("full");
  const std::string base = "class/devfreq/17000000.qcom,kgsl-3d0";
  t.Write(base + "/cur_freq", "427000000\n");
  t.Write(base + "/min_freq", "118000000\n");
  t.Write(base + "/max_freq", "812000000\n");
  t.Write(base + "/available_frequencies",
          "118000000 261000000 427000000 812000000\n");
  t.Write(base + "/cur_load", "35.5\n");
  t.Write(base + "/trans_stat", "12345\n100 5\n200 3\n");
  t.Write(base + "/governor", "sched\n");
  t.Write("class/devfreq/18000000.qcom,npu/cur_freq", "600000000\n");
  t.Write("class/devfreq/cpu0/cur_freq", "1800000\n");

  const om::GpuNpuScan scan = om::read_gpu_npu(t.root());
  REQUIRE(scan.devfreq_present);
  REQUIRE(scan.entries.size() == 3);

  const om::DevfreqEntry& gpu = FindEntry(scan.entries, "17000000.qcom,kgsl-3d0");
  CHECK(gpu.klass == om::DevfreqClass::Gpu);
  REQUIRE(gpu.cur_freq_raw.has_value());
  CHECK(*gpu.cur_freq_raw == 427000000ULL);
  REQUIRE(gpu.min_freq_raw.has_value());
  CHECK(*gpu.min_freq_raw == 118000000ULL);
  REQUIRE(gpu.max_freq_raw.has_value());
  CHECK(*gpu.max_freq_raw == 812000000ULL);
  REQUIRE(gpu.available_freqs_raw.size() == 4);
  CHECK(gpu.available_freqs_raw[0] == 118000000ULL);
  CHECK(gpu.available_freqs_raw[3] == 812000000ULL);
  REQUIRE(gpu.load_percent.has_value());
  CHECK(*gpu.load_percent == 35.5);
  REQUIRE(gpu.transition_count.has_value());
  CHECK(*gpu.transition_count == 12345ULL); // first line only, not per-state
  CHECK(gpu.governor == "sched");

  const om::DevfreqEntry& npu = FindEntry(scan.entries, "18000000.qcom,npu");
  CHECK(npu.klass == om::DevfreqClass::Npu);
  REQUIRE(npu.cur_freq_raw.has_value());
  CHECK(*npu.cur_freq_raw == 600000000ULL);
  CHECK_FALSE(npu.load_percent.has_value());      // node absent
  CHECK_FALSE(npu.transition_count.has_value());  // node absent
  CHECK(npu.governor.empty());                    // node absent -> empty

  const om::DevfreqEntry& cpu = FindEntry(scan.entries, "cpu0");
  CHECK(cpu.klass == om::DevfreqClass::Cpu);
}

TEST_CASE("devfreq entry: garbage and partial nodes degrade, never fabricate") {
  TempSysfs t("garbage");
  const std::string base = "class/devfreq/weird";
  t.Write(base + "/cur_freq", "not-a-number\n");
  t.Write(base + "/min_freq", "");
  t.Write(base + "/cur_load", "150\n");     // out of 0..100 -> unavailable
  t.Write(base + "/trans_stat", "garbage\n");
  t.Write(base + "/available_frequencies", "100 xyz 300\n"); // skip garbage
  t.Write(base + "/governor", "  powersave  \n");            // trimmed

  const om::GpuNpuScan scan = om::read_gpu_npu(t.root());
  REQUIRE(scan.devfreq_present);
  REQUIRE(scan.entries.size() == 1);
  const om::DevfreqEntry& e = scan.entries.front();
  CHECK(e.name == "weird");
  CHECK(e.klass == om::DevfreqClass::Other); // no token match
  CHECK_FALSE(e.cur_freq_raw.has_value());
  CHECK_FALSE(e.min_freq_raw.has_value());
  CHECK_FALSE(e.max_freq_raw.has_value());
  CHECK_FALSE(e.load_percent.has_value());
  CHECK_FALSE(e.transition_count.has_value());
  REQUIRE(e.available_freqs_raw.size() == 2); // "xyz" skipped, rest kept
  CHECK(e.available_freqs_raw[0] == 100ULL);
  CHECK(e.available_freqs_raw[1] == 300ULL);
  CHECK(e.governor == "powersave");
}

TEST_CASE("devfreq class: files are skipped; value-less dirs still listed") {
  TempSysfs t("oddentries");
  fs::create_directories(t.path() / "class/devfreq/emptydir");
  t.Write("class/devfreq/README", "not a device\n"); // regular file

  const om::GpuNpuScan scan = om::read_gpu_npu(t.root());
  CHECK(scan.devfreq_present); // the class exists
  // A regular file is not a device; a directory IS listed (kernel contract:
  // class/devfreq contains device dirs) even when every node is missing —
  // shown with unavailable values, never fabricated away.
  REQUIRE(scan.entries.size() == 1);
  CHECK(scan.entries.front().name == "emptydir");
  CHECK(scan.entries.front().klass == om::DevfreqClass::Other);
  CHECK_FALSE(scan.entries.front().cur_freq_raw.has_value());
  CHECK(scan.entries.front().governor.empty());
}

TEST_CASE("kgsl probe: busy %, frequency and per-pid memory (sorted, sanitized)") {
  TempSysfs t("kgsl");
  t.Write("class/kgsl/kgsl/gpu_busy_percentage", "42.5\n");
  t.Write("class/kgsl/kgsl/gpu_frequency", "512000000\n");
  t.Write("class/kgsl/kgsl/proc/1234/mem", "1048576\n");
  t.Write("class/kgsl/kgsl/proc/5678/mem", "2097152\n");
  t.Write("class/kgsl/kgsl/proc/notapid/mem", "999\n"); // non-numeric: skip

  const om::GpuNpuScan scan = om::read_gpu_npu(t.root());
  REQUIRE(scan.vendor.kgsl_present);
  REQUIRE(scan.vendor.busy_percent.has_value());
  CHECK(*scan.vendor.busy_percent == 42.5);
  REQUIRE(scan.vendor.gpu_freq_raw.has_value());
  CHECK(*scan.vendor.gpu_freq_raw == 512000000ULL);
  REQUIRE(scan.vendor.proc_mem.size() == 2);
  CHECK(scan.vendor.proc_mem[0].pid == 5678ULL); // desc by mem_bytes
  CHECK(scan.vendor.proc_mem[0].mem_bytes == 2097152ULL);
  CHECK(scan.vendor.proc_mem[1].pid == 1234ULL);
  CHECK(scan.vendor.proc_mem[1].mem_bytes == 1048576ULL);
}

TEST_CASE("kgsl probe: out-of-range and missing values degrade") {
  TempSysfs t("kgslbad");
  t.Write("class/kgsl/kgsl/gpu_busy_percentage", "150\n"); // > 100 -> nullopt
  t.Write("class/kgsl/kgsl/gpu_frequency", "???\n");
  // No proc/ dir at all.

  const om::GpuNpuScan scan = om::read_gpu_npu(t.root());
  REQUIRE(scan.vendor.kgsl_present);
  CHECK_FALSE(scan.vendor.busy_percent.has_value());
  CHECK_FALSE(scan.vendor.gpu_freq_raw.has_value());
  CHECK(scan.vendor.proc_mem.empty());
}

TEST_CASE("mali fallback: platform devfreq harvested only when class has no GPU") {
  TempSysfs t("mali_fallback");
  const std::string mali = "devices/platform/soc/mali-g76";
  t.Write(mali + "/devfreq/child_a/cur_freq", "261000\n");
  t.Write(mali + "/devfreq/child_a/governor", "mali_sched\n");
  t.Write(mali + "/devfreq/child_b/cur_freq", "not-a-number\n");

  // No devfreq class at all -> fallback harvests the platform children.
  {
    const om::GpuNpuScan scan = om::read_gpu_npu(t.root());
    CHECK(scan.vendor.mali_present);
    REQUIRE(scan.entries.size() == 2);
    const om::DevfreqEntry& a = FindEntry(scan.entries, "mali-g76:child_a");
    CHECK(a.klass == om::DevfreqClass::Gpu);
    REQUIRE(a.cur_freq_raw.has_value());
    CHECK(*a.cur_freq_raw == 261000ULL);
    CHECK(a.governor == "mali_sched");
    const om::DevfreqEntry& b = FindEntry(scan.entries, "mali-g76:child_b");
    CHECK_FALSE(b.cur_freq_raw.has_value());
  }

  // Class scan already exposes a GPU device -> no double-counted rows, but
  // mali presence is still recorded.
  t.Write("class/devfreq/mali/cur_freq", "261000\n");
  {
    const om::GpuNpuScan scan = om::read_gpu_npu(t.root());
    CHECK(scan.vendor.mali_present);
    REQUIRE(scan.entries.size() == 1);
    CHECK(scan.entries.front().name == "mali");
    CHECK(scan.entries.front().klass == om::DevfreqClass::Gpu);
  }
}

TEST_CASE("mali presence recorded even without a devfreq subtree") {
  TempSysfs t("mali_bare");
  fs::create_directories(t.path() / "devices/platform/soc/mali-g57");
  fs::create_directories(t.path() / "devices/platform/mali-direct"); // direct child too

  const om::GpuNpuScan scan = om::read_gpu_npu(t.root());
  CHECK(scan.vendor.mali_present);
  CHECK(scan.entries.empty());
}

} // namespace gpu_npu
