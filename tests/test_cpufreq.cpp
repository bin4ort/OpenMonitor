// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CPU frequency meter tests — two halves:
//
// 1. Collector (core/cpufreq.cpp) against the fixture sysfs trees under
//    tests/fixtures/cpufreq/**: kHz->MHz parsing, symlink policy grouping,
//    numeric (not lexicographic) core ordering, per-node sentinel
//    degradation (missing / empty / non-numeric / overflowing / negative
//    values), zero-is-a-valid-reading, missing-tree degradation.
//
// 2. Frequency strip (ui/tabs/tab_cpu.cpp) headless: drive DrawCpuTab
//    through real ImGui frames with a stub IDataSource that serves the
//    additive frequency fields. Asserts the "##cpu_freq" strip child
//    window exists with positive size when frequencies/cores are present,
//    degrades to "-" cells on all-sentinel input, is absent when
//    CoreCount()==0, and never emits non-finite vertices (issue #9 class).
//    The UI half compiles only when ImGui/ImPlot headers are available.

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "core/cpufreq.h"
#include "test_util.hpp"

namespace {

// ProcfsRoot for one fixture variant. The cpufreq collector reads sysfs
// only; the proc half is never touched (points at a non-existent path).
om::ProcfsRoot freq_root(const char* variant) {
  const std::string base = testutil::fixture("cpufreq");
  return om::ProcfsRoot(base + "/" + variant + "/proc",
                        base + "/" + variant + "/sys");
}

}  // namespace

TEST_SUITE("cpufreq collector") {

TEST_CASE("main fixture: per-core MHz values, numeric core ordering") {
  const auto snap = om::cpufreq::read_snapshot(freq_root("main"));

  // cpu0, cpu1, cpu2, cpu10 carry cpufreq dirs; cpu3 has none (omitted);
  // "cpu" (too short), "notacpu" (wrong prefix), the sibling "cpufreq"
  // policy container, and "cpu4294967296" (> INT32_MAX) fail the filter.
  REQUIRE(snap.cores.size() == 4);
  CHECK(snap.cores[0].core_id == 0);
  CHECK(snap.cores[0].cur_mhz == doctest::Approx(1800.0f));
  CHECK(snap.cores[1].core_id == 1);
  CHECK(snap.cores[1].cur_mhz == doctest::Approx(1800.0f));
  CHECK(snap.cores[2].core_id == 2);  // numeric order: 2 before 10
  CHECK(snap.cores[2].cur_mhz == doctest::Approx(2400.0f));
  CHECK(snap.cores[3].core_id == 10);
  CHECK(snap.cores[3].cur_mhz == doctest::Approx(1800.0f));
  for (const auto& c : snap.cores) {
    CHECK(c.core_id != 3);
    CHECK(c.core_id != 4294967296);
    CHECK(c.cur_mhz >= 0.0f);
  }
}

TEST_CASE("main fixture: symlink policies group cores into clusters") {
  const auto snap = om::cpufreq::read_snapshot(freq_root("main"));
  REQUIRE(snap.clusters.size() == 2);

  // policy0: cpu0 + cpu1 + cpu10 — their cpufreq symlinks resolve to one
  // canonical policy dir; clusters sort by lowest member core id.
  const auto& c0 = snap.clusters[0];
  CHECK(c0.policy == "policy0");
  REQUIRE(c0.cpus.size() == 3);
  CHECK(c0.cpus[0] == 0);
  CHECK(c0.cpus[1] == 1);
  CHECK(c0.cpus[2] == 10);
  CHECK(c0.cur_mhz == doctest::Approx(1800.0f));
  CHECK(c0.scaling_min_mhz == doctest::Approx(300.0f));
  CHECK(c0.scaling_max_mhz == doctest::Approx(2900.0f));
  CHECK(c0.cpuinfo_min_mhz == doctest::Approx(300.0f));
  CHECK(c0.cpuinfo_max_mhz == doctest::Approx(2900.0f));
  CHECK(c0.governor == "schedutil");  // trailing newline trimmed

  // policy1: cpu2 only; scaling_min/max nodes absent -> sentinels.
  const auto& c1 = snap.clusters[1];
  CHECK(c1.policy == "policy1");
  REQUIRE(c1.cpus.size() == 1);
  CHECK(c1.cpus[0] == 2);
  CHECK(c1.cur_mhz == doctest::Approx(2400.0f));
  CHECK(c1.scaling_min_mhz < 0.0f);
  CHECK(c1.scaling_max_mhz < 0.0f);
  CHECK(c1.cpuinfo_min_mhz == doctest::Approx(500.0f));
  CHECK(c1.cpuinfo_max_mhz == doctest::Approx(2400.0f));
  CHECK(c1.governor == "powersave");
}

TEST_CASE("garbage fixture: sentinels everywhere, zero is a valid reading") {
  const auto snap = om::cpufreq::read_snapshot(freq_root("garbage"));

  // cpu0: every node hostile; cpu1: zero current frequency;
  // cpu2: no cpufreq dir (omitted).
  REQUIRE(snap.cores.size() == 2);
  CHECK(snap.cores[0].core_id == 0);
  CHECK(snap.cores[0].cur_mhz < 0.0f);  // empty scaling_cur_freq
  CHECK(snap.cores[1].core_id == 1);
  CHECK(snap.cores[1].cur_mhz == doctest::Approx(0.0f));  // 0 is valid

  // Real per-cpu dirs (not symlinks): each cpuN/cpufreq is its own cluster
  // (basename "cpufreq" — the layout per-cpu-dir kernels expose).
  REQUIRE(snap.clusters.size() == 2);
  const auto& g0 = snap.clusters[0];
  CHECK(g0.policy == "cpufreq");
  REQUIRE(g0.cpus.size() == 1);
  CHECK(g0.cpus[0] == 0);
  CHECK(g0.cur_mhz < 0.0f);           // empty scaling_cur_freq
  CHECK(g0.scaling_min_mhz < 0.0f);   // "not-a-number": not all digits
  CHECK(g0.scaling_max_mhz < 0.0f);   // 23 digits: overflows u64
  CHECK(g0.cpuinfo_min_mhz < 0.0f);   // "-100": sign rejected
  CHECK(g0.cpuinfo_max_mhz == doctest::Approx(0.0f));  // "0": valid
  CHECK(g0.governor.empty());         // node missing

  const auto& g1 = snap.clusters[1];
  CHECK(g1.policy == "cpufreq");
  REQUIRE(g1.cpus.size() == 1);
  CHECK(g1.cpus[0] == 1);
  CHECK(g1.cur_mhz == doctest::Approx(0.0f));
  CHECK(g1.scaling_min_mhz < 0.0f);
  CHECK(g1.scaling_max_mhz < 0.0f);
  CHECK(g1.cpuinfo_min_mhz < 0.0f);
  CHECK(g1.cpuinfo_max_mhz < 0.0f);
  CHECK(g1.governor.empty());
}

TEST_CASE("missing sysfs tree: empty snapshot, no crash") {
  om::ProcfsRoot root(testutil::fixture("cpufreq/no-such-tree/proc"),
                      testutil::fixture("cpufreq/no-such-tree/sys"));
  const auto snap = om::cpufreq::read_snapshot(root);
  CHECK(snap.cores.empty());
  CHECK(snap.clusters.empty());
}

TEST_CASE("cpu dir without cpu entries: empty snapshot") {
  const auto snap = om::cpufreq::read_snapshot(freq_root("empty"));
  CHECK(snap.cores.empty());
  CHECK(snap.clusters.empty());
}

TEST_CASE("default struct sentinels") {
  const om::cpufreq::CoreFreq cf;
  CHECK(cf.core_id == -1);
  CHECK(cf.cur_mhz < 0.0f);

  const om::cpufreq::ClusterFreq c;
  CHECK(c.policy.empty());
  CHECK(c.cpus.empty());
  CHECK(c.cur_mhz < 0.0f);
  CHECK(c.scaling_min_mhz < 0.0f);
  CHECK(c.scaling_max_mhz < 0.0f);
  CHECK(c.cpuinfo_min_mhz < 0.0f);
  CHECK(c.cpuinfo_max_mhz < 0.0f);
  CHECK(c.governor.empty());
}

}  // namespace test suite "cpufreq collector"

// ---------------------------------------------------------------------------
// Frequency strip — headless UI half.
// ---------------------------------------------------------------------------

#if defined(__has_include)
#if __has_include("imgui.h") && __has_include("implot.h")
#define OM_UI_FREQ_TESTS 1
#endif
#endif

#ifdef OM_UI_FREQ_TESTS

#include <algorithm>
#include <span>

#include "imgui.h"
#include "imgui_internal.h"  // ImGuiContext::Windows — strip-window assertions
#include "implot.h"

#include "ui/data_source.h"
#include "ui/tabs/tab_cpu.h"
#include "ui/theme.h"

namespace {

// Stub IDataSource serving test-controlled frequency data. Cluster view
// rows are rebuilt inside GetCpu() from backing storage: the test mutates
// the stub between frames, so string_view/span members must never dangle.
class FreqStubSource final : public om::ui::IDataSource {
public:
  explicit FreqStubSource(int cores) : core_count(cores) {
    const int n = std::max(0, cores);
    per_core.assign(static_cast<size_t>(n), 12.5f);
    per_core_freq.assign(static_cast<size_t>(n), -1.0f);  // all "-" default
    core_histories.assign(static_cast<size_t>(n), std::vector<float>(8, 15.0f));
    total_history.assign(8, 20.0f);
  }

  int CoreCount() const override { return core_count; }
  void Update(float) override {}

  om::ui::CpuSample GetCpu() override {
    ++get_cpu_calls;
    cluster_views.clear();
    cluster_views.reserve(cluster_policies.size());
    for (size_t i = 0; i < cluster_policies.size(); ++i) {
      om::ui::CpuClusterFreq v;
      v.policy = cluster_policies[i];
      v.cpus = cluster_cpus[i];
      v.cur_mhz = cluster_cur[i];
      v.scaling_min_mhz = cluster_smin[i];
      v.scaling_max_mhz = cluster_smax[i];
      v.cpuinfo_min_mhz = cluster_cmin[i];
      v.cpuinfo_max_mhz = cluster_cmax[i];
      v.governor = cluster_govs[i];
      cluster_views.push_back(v);
    }
    om::ui::CpuSample s{};
    s.total_percent = 12.5f;
    s.per_core_percent = std::span<const float>(per_core);
    s.load_1 = 0.4f;
    s.load_5 = 0.3f;
    s.load_15 = 0.2f;
    s.max_freq_mhz = max_freq_mhz;
    s.max_temp_c = max_temp_c;
    s.governor = governor;
    s.per_core_freq_mhz = std::span<const float>(per_core_freq);
    s.clusters = std::span<const om::ui::CpuClusterFreq>(cluster_views);
    return s;
  }

  om::ui::MemSample GetMem() override { return {}; }

  std::span<const om::ui::ProcessSample> TopProcesses() override {
    ++top_processes_calls;
    return {};
  }

  om::ui::NetSample GetNet() override {
    ++get_net_calls;
    return {};
  }

  std::span<const float> CpuTotalHistory() override {
    ++total_history_calls;
    return std::span<const float>(total_history);
  }

  std::span<const float> CpuCoreHistory(int core) override {
    ++core_history_calls;
    if (core < 0 || core >= core_count) return {};
    return std::span<const float>(core_histories[static_cast<size_t>(core)]);
  }

  std::span<const float> MemUsedHistory() override { return {}; }
  std::span<const float> MemSwapHistory() override { return {}; }
  std::span<const float> NetRxHistory() override { return {}; }
  std::span<const float> NetTxHistory() override { return {}; }

  // -- test data -------------------------------------------------------------

  void SetCoreFreq(int core, float mhz) {
    if (core >= 0 && core < static_cast<int>(per_core_freq.size())) {
      per_core_freq[static_cast<size_t>(core)] = mhz;
    }
  }

  void AddCluster(std::string policy, std::vector<int> cpus, float cur,
                  float smin, float smax, float cmin, float cmax,
                  std::string gov) {
    cluster_policies.push_back(std::move(policy));
    cluster_cpus.push_back(std::move(cpus));
    cluster_cur.push_back(cur);
    cluster_smin.push_back(smin);
    cluster_smax.push_back(smax);
    cluster_cmin.push_back(cmin);
    cluster_cmax.push_back(cmax);
    cluster_govs.push_back(std::move(gov));
  }

  int core_count = 0;
  float max_freq_mhz = -1.0f;
  float max_temp_c = -1.0f;
  std::string governor;

private:
  std::vector<float> per_core;
  std::vector<float> per_core_freq;
  std::vector<std::string> cluster_policies;
  std::vector<std::vector<int>> cluster_cpus;
  std::vector<float> cluster_cur;
  std::vector<float> cluster_smin;
  std::vector<float> cluster_smax;
  std::vector<float> cluster_cmin;
  std::vector<float> cluster_cmax;
  std::vector<std::string> cluster_govs;
  std::vector<om::ui::CpuClusterFreq> cluster_views;
  std::vector<std::vector<float>> core_histories;
  std::vector<float> total_history;

  // span-consumption counters
  int get_cpu_calls = 0;
  int get_net_calls = 0;
  int top_processes_calls = 0;
  int total_history_calls = 0;
  int core_history_calls = 0;
};

// Headless ImGui + ImPlot context with the app theme and font, mirroring
// OmUiInit minus the window system (same construction as the CPU-tab suite).
class HeadlessUi {
public:
  explicit HeadlessUi(float width, float height) {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(width, height);
    io.IniFilename = nullptr;  // never write imgui.ini from tests
    io.LogFilename = nullptr;
    const om::ui::ThemeColors colors = om::ui::DarkTheme();
    om::ui::ApplyTheme(ImGui::GetStyle(), colors);
    om::ui::LoadUiFont(*io.Fonts, om::ui::kBaseFontSize);  // embedded fallback
    io.Fonts->Build();
    ImPlot::CreateContext();
    om::ui::ApplyImPlotTheme(ImPlot::GetStyle(), colors);
  }
  ~HeadlessUi() {
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
  }
  HeadlessUi(const HeadlessUi&) = delete;
  HeadlessUi& operator=(const HeadlessUi&) = delete;
};

// One full frame: NewFrame -> window -> DrawCpuTab -> Render.
void RenderFreqFrame(FreqStubSource& src) {
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
  ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
  ImGui::Begin("cpu_freq_test", nullptr,
               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                   ImGuiWindowFlags_NoCollapse |
                   ImGuiWindowFlags_NoSavedSettings);
  om::ui::DrawCpuTab(src, om::ui::DarkTheme());
  ImGui::End();
  ImGui::Render();
}

// Draw-data sanity: every command addresses vertices (or indices) within its
// list's buffers, and NO vertex may carry a non-finite coordinate (issue #9
// class — sentinel values must never become NaN plot positions).
void ValidateFreqDrawData() {
  const ImDrawData* dd = ImGui::GetDrawData();
  REQUIRE(dd != nullptr);
  std::size_t total_verts = 0;
  std::size_t bad = 0;
  for (int i = 0; i < dd->CmdListsCount; ++i) {
    const ImDrawList* list = dd->CmdLists[i];
    total_verts += static_cast<std::size_t>(list->VtxBuffer.Size);
    for (int v = 0; v < list->VtxBuffer.Size; ++v) {
      const ImVec2& p = list->VtxBuffer[static_cast<std::size_t>(v)].pos;
      if (!std::isfinite(p.x) || !std::isfinite(p.y)) ++bad;
    }
    for (const ImDrawCmd& cmd : list->CmdBuffer) {
      if (list->IdxBuffer.Size > 0) {
        REQUIRE(static_cast<std::size_t>(cmd.IdxOffset) +
                    static_cast<std::size_t>(cmd.ElemCount) <=
                static_cast<std::size_t>(list->IdxBuffer.Size));
        for (std::size_t k = 0; k < static_cast<std::size_t>(cmd.ElemCount);
             ++k) {
          const ImDrawIdx idx =
              list->IdxBuffer[static_cast<std::size_t>(cmd.IdxOffset) + k];
          REQUIRE(static_cast<std::size_t>(idx) <
                  static_cast<std::size_t>(list->VtxBuffer.Size));
        }
      } else {
        REQUIRE(static_cast<std::size_t>(cmd.VtxOffset) +
                    static_cast<std::size_t>(cmd.ElemCount) <=
                static_cast<std::size_t>(list->VtxBuffer.Size));
      }
    }
  }
  CHECK(bad == 0);
  CHECK(total_verts > 0);
}

// Find the frequency-strip child window (created only when strip_h > 0).
// ImGui names child windows "<parent path>/##<name>_<hash>", so match the
// "##cpu_freq" segment: the plain frame window ("cpu_freq_test") contains
// no "##", so it cannot collide with this match.
ImGuiWindow* FindFreqStripWindow() {
  ImGuiContext& ctx = *ImGui::GetCurrentContext();
  for (int i = 0; i < ctx.Windows.Size; ++i) {
    const ImGuiWindow* w = ctx.Windows[static_cast<std::size_t>(i)];
    if (w->Name != nullptr && std::strstr(w->Name, "##cpu_freq") != nullptr) {
      return const_cast<ImGuiWindow*>(w);
    }
  }
  return nullptr;
}

// Grid-cell child windows ("##core_cell", disambiguated by PushID) — used to
// prove the frequency strip does not disturb the core grid.
int CountFreqCellWindows() {
  ImGuiContext& ctx = *ImGui::GetCurrentContext();
  int n = 0;
  for (int i = 0; i < ctx.Windows.Size; ++i) {
    const ImGuiWindow* w = ctx.Windows[static_cast<std::size_t>(i)];
    if (w->Name != nullptr && std::strstr(w->Name, "core_cell") != nullptr) {
      ++n;
    }
  }
  return n;
}

}  // namespace

TEST_SUITE("cpu frequency strip (headless)") {

TEST_CASE("strip: present with data, both orientations, grid intact") {
  for (const bool landscape : {false, true}) {
    HeadlessUi ui{landscape ? 1920.0f : 1080.0f,
                  landscape ? 1080.0f : 1920.0f};
    FreqStubSource src{8};
    for (int c = 0; c < 8; ++c) src.SetCoreFreq(c, 300.0f + 150.0f * c);
    src.AddCluster("policy0", {0, 1, 2, 3}, 1200.0f, 300.0f, 2900.0f, 300.0f,
                   2900.0f, "schedutil");
    src.AddCluster("policy1", {4, 5, 6, 7}, 1800.0f, 300.0f, 2400.0f, 300.0f,
                   2400.0f, "powersave");

    for (int f = 0; f < 3; ++f) {
      RenderFreqFrame(src);
      ValidateFreqDrawData();
    }

    ImGuiWindow* strip = FindFreqStripWindow();
    INFO("landscape=" << landscape);
    REQUIRE(strip != nullptr);
    CHECK(strip->Size.x > 0.0f);
    CHECK(strip->Size.y > 0.0f);
    // The strip must not disturb the core grid: one cell per core.
    CHECK(CountFreqCellWindows() == 8);
  }
}

TEST_CASE("strip: all-sentinel frequencies degrade to dashes") {
  HeadlessUi ui{1080.0f, 1920.0f};
  FreqStubSource src{4};  // per_core_freq stays all -1, no clusters
  for (int f = 0; f < 2; ++f) {
    RenderFreqFrame(src);
    ValidateFreqDrawData();
  }
  ImGuiWindow* strip = FindFreqStripWindow();
  REQUIRE(strip != nullptr);  // cores present -> strip renders "-" cells
  CHECK(strip->Size.y > 0.0f);
}

TEST_CASE("strip: absent when CoreCount()==0 (first-tick degradation)") {
  HeadlessUi ui{1080.0f, 1920.0f};
  FreqStubSource src{0};
  // Clusters without cores: the strip is built from per-core cells, so it
  // stays hidden until the grid exists (SPEC §7 first-tick placeholder).
  src.AddCluster("policy0", {0}, 1800.0f, 300.0f, 2900.0f, 300.0f, 2900.0f,
                 "schedutil");
  for (int f = 0; f < 2; ++f) {
    RenderFreqFrame(src);
    ValidateFreqDrawData();
  }
  CHECK(FindFreqStripWindow() == nullptr);
  CHECK(CountFreqCellWindows() == 0);
}

TEST_CASE("strip: non-finite frequencies render as dashes, never NaN") {
  HeadlessUi ui{1080.0f, 1920.0f};
  FreqStubSource src{6};
  src.SetCoreFreq(0, std::numeric_limits<float>::quiet_NaN());
  src.SetCoreFreq(1, std::numeric_limits<float>::infinity());
  src.SetCoreFreq(2, -std::numeric_limits<float>::infinity());
  src.SetCoreFreq(3, -2.0f);  // negative sentinel
  src.SetCoreFreq(4, 0.0f);   // valid zero
  src.SetCoreFreq(5, 1234.5f);
  for (int f = 0; f < 3; ++f) {
    RenderFreqFrame(src);
    ValidateFreqDrawData();  // asserts zero non-finite vertices
  }
  REQUIRE(FindFreqStripWindow() != nullptr);
}

TEST_CASE("strip: cluster-only sample with cores renders, sentinels safe") {
  HeadlessUi ui{1920.0f, 1080.0f};
  FreqStubSource src{4};
  src.SetCoreFreq(0, 1800.0f);  // cores 1..3 stay sentinel
  // Cluster with every field sentinel except current: exercises the "-"
  // paths of the cluster summary (range, governor).
  src.AddCluster("policy9", {0, 1, 2, 3}, 1800.0f, -1.0f, -1.0f, -1.0f, -1.0f,
                 "");
  for (int f = 0; f < 2; ++f) {
    RenderFreqFrame(src);
    ValidateFreqDrawData();
  }
  REQUIRE(FindFreqStripWindow() != nullptr);
  CHECK(CountFreqCellWindows() == 4);
}

}  // namespace test suite "cpu frequency strip (headless)"

#endif  // OM_UI_FREQ_TESTS
