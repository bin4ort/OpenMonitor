// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CPU tab headless UI tests (ui/tabs/tab_cpu.cpp + ui/widgets/core_grid.cpp +
// ui/widgets/history_graph.cpp): drive DrawCpuTab through real ImGui frames
// (NewFrame -> draw -> Render -> consume draw data) against a stub IDataSource
// implementing the FULL frozen contract.
//
// Coverage (user layout spec 2026-12-20 + SPEC §7 degradation + issue #9):
//  - responsive grid planning for core counts {1, 4, 6, 8, 12, 24} in
//    portrait (1080x1920) and landscape (1920x1080) phone areas;
//  - grid cell count == core count (counted via the child windows the widget
//    creates — a fabricated/missing cell shows up here);
//  - sentinel degradation: CoreCount()==0 (first tick), all-negative values,
//    NaN/inf/out-of-range history samples, empty per-core histories, mixed
//    availability, zero/one/two-sample and growing ring histories;
//  - issue #9 regression: NO draw-data vertex may be non-finite (sentinels
//    must be sanitized to gaps/clamps before reaching ImPlot, never plotted
//    as "-1" coordinates), and command bounds stay sane;
//  - tab separation: the CPU tab never touches NET/PROC data.
// No GPU/window needed — ImGui runs headless.

#include <doctest/doctest.h>

#if defined(__has_include)
#if __has_include("imgui.h") && __has_include("implot.h")
#define OM_UI_TAB_TESTS 1
#endif
#endif

#ifdef OM_UI_TAB_TESTS

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h" // ImGuiContext::Windows — cell-count assertions
#include "implot.h"

#include "ui/data_source.h"
#include "ui/tabs/tab_cpu.h"
#include "ui/theme.h"
#include "ui/widgets/core_grid.h"
#include "ui/widgets/graph_sanitize.h"
#include "ui/widgets/history_graph.h"

namespace {

// ---------------------------------------------------------------------------
// Stub data source: implements the FULL frozen IDataSource contract with
// CPU-focused, test-controlled data (the CPU tab is the subject; the other
// getters exist for contract completeness and are counted to prove the tab
// never touches them).
// ---------------------------------------------------------------------------
class StubSource final : public om::ui::IDataSource {
public:
    explicit StubSource(int cores) : core_count(cores) {
        core_histories.assign(static_cast<size_t>(std::max(0, cores)), {});
        per_core.assign(static_cast<size_t>(std::max(0, cores)), 0.0f);
    }

    int CoreCount() const override { return core_count; }
    void Update(float) override {}

    om::ui::CpuSample GetCpu() override {
        ++get_cpu_calls;
        om::ui::CpuSample s{};
        s.total_percent = total_percent;
        s.per_core_percent = std::span<const float>(per_core);
        s.load_1 = load_1;
        s.load_5 = load_5;
        s.load_15 = load_15;
        s.max_freq_mhz = max_freq_mhz;
        s.max_temp_c = max_temp_c;
        s.governor = governor;
        // Additive frequency field (user layout spec 2026-12-23): served only
        // when the test populated it, so existing cases keep the empty-span
        // (all "-") behavior.
        if (!per_core_freq.empty())
            s.per_core_freq_mhz = std::span<const float>(per_core_freq);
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

    // -- test data -----------------------------------------------------------

    int core_count = 0;
    float total_percent = 0.0f;
    std::vector<float> per_core;
    std::vector<float> per_core_freq;            // [core_count] MHz, <0 = "-"
    std::vector<std::vector<float>> core_histories; // [core_count]
    std::vector<float> total_history;
    float load_1 = 0.0f;
    float load_5 = 0.0f;
    float load_15 = 0.0f;
    float max_freq_mhz = -1.0f;
    float max_temp_c = -1.0f;
    std::string governor;

    // -- span-consumption counters -------------------------------------------

    int get_cpu_calls = 0;
    int get_net_calls = 0;
    int top_processes_calls = 0;
    int total_history_calls = 0;
    int core_history_calls = 0;

    // -- helpers -------------------------------------------------------------

    // Re-target the stub at a different core count (first-tick transitions).
    void SetCores(int n) {
        core_count = n;
        core_histories.assign(static_cast<size_t>(std::max(0, n)), {});
        per_core.assign(static_cast<size_t>(std::max(0, n)), 0.0f);
        // Frequency slots follow the core count; new slots default to the
        // sentinel (-1 = unavailable), never a fabricated reading.
        per_core_freq.assign(static_cast<size_t>(std::max(0, n)), -1.0f);
    }

    void SetCoreFreq(int core, float mhz) {
        if (core >= 0 && core < static_cast<int>(per_core_freq.size()))
            per_core_freq[static_cast<size_t>(core)] = mhz;
    }

    // Plausible populated device: valid percentages, full 300-sample rings,
    // plausible per-core frequencies.
    void PopulateValid() {
        total_percent = 42.5f;
        load_1 = 1.23f;
        load_5 = 0.98f;
        load_15 = 0.76f;
        max_freq_mhz = 2400.0f;
        max_temp_c = 45.3f;
        governor = "schedutil";
        per_core_freq.assign(static_cast<size_t>(std::max(0, core_count)), -1.0f);
        for (int c = 0; c < core_count; ++c) {
            per_core[static_cast<size_t>(c)] =
                static_cast<float>((c * 37) % 101); // 0..100 spread
            per_core_freq[static_cast<size_t>(c)] =
                static_cast<float>(1200 + (c % 5) * 300); // 1200..2400 MHz
            auto& h = core_histories[static_cast<size_t>(c)];
            h.resize(300);
            for (int i = 0; i < 300; ++i)
                h[static_cast<size_t>(i)] =
                    static_cast<float>((c * 13 + i * 7) % 97) + 1.0f; // 1..97
        }
        total_history.resize(300);
        for (int i = 0; i < 300; ++i)
            total_history[static_cast<size_t>(i)] =
                static_cast<float>(i % 60) + 5.0f; // 5..64
    }
};

// ---------------------------------------------------------------------------
// Headless ImGui + ImPlot context with the app theme and font, mirroring
// OmUiInit minus the window system. io.DisplaySize drives the main viewport,
// which is what IsLandscape() inspects (portrait 1080x1920 / landscape
// 1920x1080 phone sizes).
// ---------------------------------------------------------------------------
class HeadlessUi {
public:
    explicit HeadlessUi(float width, float height) {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(width, height);
        io.IniFilename = nullptr; // never write imgui.ini from tests
        io.LogFilename = nullptr;
        const om::ui::ThemeColors colors = om::ui::DarkTheme();
        om::ui::ApplyTheme(ImGui::GetStyle(), colors);
        om::ui::LoadUiFont(*io.Fonts, om::ui::kBaseFontSize); // embedded fallback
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
void RenderCpuFrame(StubSource& src) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("cpu_tab_test", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    om::ui::DrawCpuTab(src, om::ui::DarkTheme());
    ImGui::End();
    ImGui::Render();
}

// Consume the frame's draw data and check it is structurally sane: every
// draw command must address vertices (or indices into vertices) within its
// list's buffers. A tab that overruns a history span would show up here (and
// under ASan/UBSan in the verification build).
void ValidateDrawData() {
    const ImDrawData* dd = ImGui::GetDrawData();
    REQUIRE(dd != nullptr);
    std::size_t total_verts = 0;
    for (int i = 0; i < dd->CmdListsCount; ++i) {
        const ImDrawList* list = dd->CmdLists[i];
        total_verts += static_cast<std::size_t>(list->VtxBuffer.Size);
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (list->IdxBuffer.Size > 0) {
                REQUIRE(static_cast<std::size_t>(cmd.IdxOffset) +
                            static_cast<std::size_t>(cmd.ElemCount) <=
                        static_cast<std::size_t>(list->IdxBuffer.Size));
                for (std::size_t k = 0; k < static_cast<std::size_t>(cmd.ElemCount); ++k) {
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
    // Something must have been drawn (the headline text alone guarantees it).
    CHECK(total_verts > 0);
}

// Issue #9 regression guard: no draw-data vertex may carry a non-finite
// coordinate. Sentinel (-1/NaN) samples that reach ImPlot unsanitized would
// show up here as NaN positions (garbage segments / solid-fill blocks).
std::size_t CountNonFiniteVertices() {
    const ImDrawData* dd = ImGui::GetDrawData();
    if (dd == nullptr) return 0;
    std::size_t bad = 0;
    for (int i = 0; i < dd->CmdListsCount; ++i) {
        const ImDrawList* list = dd->CmdLists[i];
        for (int v = 0; v < list->VtxBuffer.Size; ++v) {
            const ImVec2& p = list->VtxBuffer[static_cast<std::size_t>(v)].pos;
            if (!std::isfinite(p.x) || !std::isfinite(p.y)) ++bad;
        }
    }
    return bad;
}

// Count the grid-cell child windows created so far. The core-grid widget
// names every cell child "##core_cell" (IDs are disambiguated by PushID), so
// this equals the number of cells actually laid out — fabricated or missing
// cells fail the count.
int CountCellWindows() {
    ImGuiContext& ctx = *ImGui::GetCurrentContext();
    int n = 0;
    for (int i = 0; i < ctx.Windows.Size; ++i) {
        const ImGuiWindow* w = ctx.Windows[static_cast<std::size_t>(i)];
        if (w->Name != nullptr && std::strstr(w->Name, "core_cell") != nullptr) ++n;
    }
    return n;
}

// Find the grid's hosting child window ("##cpu_grid", created by DrawCpuTab).
// ImGui names child windows "<parent path>/##<name>_<hash>"; the plain frame
// window ("cpu_tab_test") contains no "##", so it cannot collide. Returns
// nullptr when the grid band collapsed to zero height.
ImGuiWindow* FindGridWindow() {
    ImGuiContext& ctx = *ImGui::GetCurrentContext();
    for (int i = 0; i < ctx.Windows.Size; ++i) {
        const ImGuiWindow* w = ctx.Windows[static_cast<std::size_t>(i)];
        if (w->Name != nullptr && std::strstr(w->Name, "##cpu_grid") != nullptr) {
            return const_cast<ImGuiWindow*>(w);
        }
    }
    return nullptr;
}

// Drive `frames` full frames, validating draw-data bounds + finiteness.
void RunCpuFrames(StubSource& src, int frames) {
    for (int f = 0; f < frames; ++f) {
        RenderCpuFrame(src);
        ValidateDrawData();
        CHECK(CountNonFiniteVertices() == 0);
    }
}

} // namespace

TEST_SUITE("cpu tab (headless)") {

// ---------------------------------------------------------------------------
// Grid planning (pure function — no ImGui context needed). User layout spec
// 2026-12-23: TWO columns by default (one for a single core), as many rows as
// needed; the explicit `columns` knob is the headroom for tablets / many-core
// devices / NPU-GPU reuse. Rows overflow and scroll instead of compressing.
// ---------------------------------------------------------------------------
TEST_CASE("plan: phone default is two columns, rows as needed") {
    // ~1040x1240 usable grid area on a 1080x1920 portrait phone.
    constexpr float kW = 1040.0f;
    constexpr float kH = 1240.0f;
    constexpr float kAspect = 16.0f / 9.0f;
    // Single core -> one column (a lone half-width cell would be silly).
    auto p1 = om::ui::widgets::PlanCoreGrid(1, kW, kH, kAspect);
    CHECK(p1.cols == 1);
    CHECK(p1.rows == 1);
    // Spec core counts -> 2 columns x ceil(cores/2) rows.
    auto p4 = om::ui::widgets::PlanCoreGrid(4, kW, kH, kAspect);
    CHECK(p4.cols == 2);
    CHECK(p4.rows == 2);
    auto p6 = om::ui::widgets::PlanCoreGrid(6, kW, kH, kAspect);
    CHECK(p6.cols == 2);
    CHECK(p6.rows == 3);
    auto p8 = om::ui::widgets::PlanCoreGrid(8, kW, kH, kAspect);
    CHECK(p8.cols == 2); // 8 cores fit a phone portrait as 2x4
    CHECK(p8.rows == 4);
    auto p12 = om::ui::widgets::PlanCoreGrid(12, kW, kH, kAspect);
    CHECK(p12.cols == 2);
    CHECK(p12.rows == 6);
    auto p24 = om::ui::widgets::PlanCoreGrid(24, kW, kH, kAspect);
    CHECK(p24.cols == 2);
    CHECK(p24.rows == 12);
    // Odd counts: the last row may be partially filled, never a third column.
    auto p5 = om::ui::widgets::PlanCoreGrid(5, kW, kH, kAspect);
    CHECK(p5.cols == 2);
    CHECK(p5.rows == 3);
}

TEST_CASE("plan: orientation does not change the default (columns is the knob)") {
    // ~1840x560 usable grid band on a 1920x1080 landscape phone: the spec's
    // phone default is two columns regardless of orientation; wide devices
    // expand via the explicit `columns` argument instead.
    constexpr float kW = 1840.0f;
    constexpr float kH = 560.0f;
    constexpr float kAspect = 16.0f / 9.0f;
    auto p4 = om::ui::widgets::PlanCoreGrid(4, kW, kH, kAspect);
    CHECK(p4.cols == 2);
    CHECK(p4.rows == 2);
    auto p24 = om::ui::widgets::PlanCoreGrid(24, kW, kH, kAspect);
    CHECK(p24.cols == 2);
    CHECK(p24.rows == 12);
}

TEST_CASE("plan: explicit columns override, clamped to [1, cores]") {
    constexpr float kW = 1040.0f;
    constexpr float kH = 1240.0f;
    constexpr float kAspect = 16.0f / 9.0f;
    // Tablet / many-core headroom: 8 cores in 4 columns -> 4x2.
    auto p8x4 = om::ui::widgets::PlanCoreGrid(8, kW, kH, kAspect, 4);
    CHECK(p8x4.cols == 4);
    CHECK(p8x4.rows == 2);
    // One column (narrow list reuse): 8 cores -> 8x1.
    auto p8x1 = om::ui::widgets::PlanCoreGrid(8, kW, kH, kAspect, 1);
    CHECK(p8x1.cols == 1);
    CHECK(p8x1.rows == 8);
    // columns > cores clamps down to the core count.
    auto p3x8 = om::ui::widgets::PlanCoreGrid(3, kW, kH, kAspect, 8);
    CHECK(p3x8.cols == 3);
    CHECK(p3x8.rows == 1);
    // columns <= 0 falls back to the phone default (never a crash).
    auto pn = om::ui::widgets::PlanCoreGrid(8, kW, kH, kAspect, 0);
    CHECK(pn.cols == 2);
    CHECK(pn.rows == 4);
    auto pneg = om::ui::widgets::PlanCoreGrid(8, kW, kH, kAspect, -3);
    CHECK(pneg.cols == 2);
    CHECK(pneg.rows == 4);
}

TEST_CASE("plan: degenerate inputs return an empty plan") {
    constexpr float kAspect = 16.0f / 9.0f;
    CHECK(om::ui::widgets::PlanCoreGrid(0, 1000.0f, 800.0f, kAspect).cols == 0);
    CHECK(om::ui::widgets::PlanCoreGrid(-3, 1000.0f, 800.0f, kAspect).rows == 0);
    CHECK(om::ui::widgets::PlanCoreGrid(8, 0.0f, 800.0f, kAspect).cols == 0);
    CHECK(om::ui::widgets::PlanCoreGrid(8, 1000.0f, -1.0f, kAspect).cols == 0);
    CHECK(om::ui::widgets::PlanCoreGrid(8, 1000.0f, 800.0f, 0.0f).rows == 0);
    CHECK(om::ui::widgets::PlanCoreGrid(8, 1000.0f, 800.0f, -1.0f).rows == 0);
    // Cells never exceed the core count in either dimension.
    auto p = om::ui::widgets::PlanCoreGrid(5, 1000.0f, 800.0f, kAspect);
    CHECK(p.cols >= 1);
    CHECK(p.cols <= 5);
    CHECK(p.rows >= 1);
    CHECK(p.rows <= 5);
}

// ---------------------------------------------------------------------------
// Cell text formatting (pure — SPEC §7 sentinel convention).
// ---------------------------------------------------------------------------
TEST_CASE("cells: core number / frequency / load text per the sentinel rule") {
    using om::ui::widgets::CoreCellFreqText;
    using om::ui::widgets::CoreCellLabelText;
    using om::ui::widgets::CoreCellLoadText;
    CHECK(CoreCellLabelText(0) == "Core 0");
    CHECK(CoreCellLabelText(3) == "Core 3");
    CHECK(CoreCellLabelText(23) == "Core 23");
    // Frequency: finite and >= 0 -> MHz; sentinel / non-finite -> "-".
    CHECK(CoreCellFreqText(1800.0f) == "1800 MHz");
    CHECK(CoreCellFreqText(0.0f) == "0 MHz"); // zero is a valid reading
    CHECK(CoreCellFreqText(2399.6f) == "2400 MHz");
    CHECK(CoreCellFreqText(-1.0f) == "-");
    CHECK(CoreCellFreqText(std::numeric_limits<float>::quiet_NaN()) == "-");
    CHECK(CoreCellFreqText(std::numeric_limits<float>::infinity()) == "-");
    // Load: percent, clamped to 0..100; sentinel / non-finite -> "-".
    CHECK(CoreCellLoadText(42.0f) == "42%");
    CHECK(CoreCellLoadText(0.0f) == "0%");
    CHECK(CoreCellLoadText(100.0f) == "100%");
    CHECK(CoreCellLoadText(150.0f) == "100%"); // clamped, never ">100%"
    CHECK(CoreCellLoadText(-1.0f) == "-");
    CHECK(CoreCellLoadText(std::numeric_limits<float>::quiet_NaN()) == "-");
}

// ---------------------------------------------------------------------------
// Populated renders — every core count, both orientations.
// ---------------------------------------------------------------------------
TEST_CASE("populated: all spec core counts render, portrait + landscape") {
    for (const int cores : {1, 4, 6, 8, 12, 24}) {
        for (const bool landscape : {false, true}) {
            HeadlessUi ui{landscape ? 1920.0f : 1080.0f,
                          landscape ? 1080.0f : 1920.0f};
            StubSource src{cores};
            src.PopulateValid();
            const int frames = 3;
            RunCpuFrames(src, frames);
            INFO("cores=" << cores << " landscape=" << landscape);
            // One grid cell per core — no fabricated, no missing.
            CHECK(CountCellWindows() == cores);
            // The tab reads one per-core history span per core per frame and
            // never touches NET/PROC data.
            CHECK(src.core_history_calls == cores * frames);
            CHECK(src.total_history_calls == frames);
            CHECK(src.get_cpu_calls >= frames);
            CHECK(src.get_net_calls == 0);
            CHECK(src.top_processes_calls == 0);
        }
    }
}

TEST_CASE("populated: very high core count (64) stays sane") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src{64};
    src.PopulateValid();
    RunCpuFrames(src, 2);
    CHECK(CountCellWindows() == 64);
    CHECK(src.core_history_calls == 128);
}

// ---------------------------------------------------------------------------
// SPEC §7 degradation paths.
// ---------------------------------------------------------------------------
TEST_CASE("degradation: CoreCount()==0 renders placeholder, no cells") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src{0}; // first tick / unavailable collector
    src.total_percent = -1.0f;
    src.load_1 = -1.0f;
    src.load_5 = -1.0f;
    src.load_15 = -1.0f;
    RunCpuFrames(src, 3);
    CHECK(CountCellWindows() == 0); // graceful empty state, never fabricated
    CHECK(src.get_cpu_calls >= 3);
    CHECK(src.core_history_calls == 0); // no per-core spans requested
}

TEST_CASE("degradation: all sentinels (-1) render dashes, no NaN vertices") {
    // Issue #9 leak path: total -1.0 / loads -1.00 used to print as "-1.0%"
    // / "-1.00"; histories full of -1 used to plot below the axis. Both the
    // text and the widget sanitization are covered by the finiteness check.
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src{8};
    src.total_percent = -1.0f;
    src.load_1 = -1.0f;
    src.load_5 = -1.0f;
    src.load_15 = -1.0f;
    src.max_freq_mhz = -1.0f;
    src.max_temp_c = -1.0f;
    src.governor.clear();
    src.per_core.assign(8, -1.0f);
    for (auto& h : src.core_histories) h.assign(300, -1.0f);
    src.total_history.assign(300, -1.0f);
    RunCpuFrames(src, 3);
    CHECK(CountCellWindows() == 8); // cells still exist (labels/dashes)
    CHECK(CountNonFiniteVertices() == 0);
}

TEST_CASE("degradation: NaN/inf/out-of-range samples never reach vertices") {
    HeadlessUi ui{1920.0f, 1080.0f};
    StubSource src{6};
    src.total_percent = -1.0f;
    src.per_core = {10.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(),
                    150.0f, std::numeric_limits<float>::infinity(), -0.5f};
    const float nan_v = std::numeric_limits<float>::quiet_NaN();
    const float inf_v = std::numeric_limits<float>::infinity();
    for (int c = 0; c < 6; ++c) {
        auto& h = src.core_histories[static_cast<size_t>(c)];
        h.resize(64);
        for (int i = 0; i < 64; ++i) {
            switch ((c + i) % 6) {
                case 0: h[static_cast<size_t>(i)] = -1.0f; break;   // sentinel
                case 1: h[static_cast<size_t>(i)] = nan_v; break;   // NaN
                case 2: h[static_cast<size_t>(i)] = inf_v; break;   // +inf
                case 3: h[static_cast<size_t>(i)] = 150.0f; break;  // above range
                case 4: h[static_cast<size_t>(i)] = -25.0f; break;  // sentinel-ish
                default: h[static_cast<size_t>(i)] = 33.0f + i; break; // valid
            }
        }
    }
    src.total_history.assign(64, nan_v); // all-NaN total ring
    RunCpuFrames(src, 3);
    CHECK(CountCellWindows() == 6);
    CHECK(CountNonFiniteVertices() == 0); // the regression guard that matters
}

TEST_CASE("degradation: filled total history of all sentinels clamps safely") {
    // The filled (PlotShaded) renderer has no NaN support: -1 entries must
    // clamp to the fill baseline instead of producing a below-zero block.
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src{4};
    src.total_percent = 0.0f;
    src.total_history.assign(300, -1.0f);
    for (auto& h : src.core_histories) h.assign(300, -1.0f);
    src.per_core.assign(4, -1.0f);
    RunCpuFrames(src, 3);
    CHECK(CountNonFiniteVertices() == 0);
}

TEST_CASE("empty: cores exist but every history is empty") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src{8}; // empty vectors: cells render label rows only
    RunCpuFrames(src, 3);
    CHECK(CountCellWindows() == 8);
    CHECK(src.total_history.empty()); // sanity: stub really is empty
}

TEST_CASE("boundaries: zero, one, two samples and a growing ring") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src{4};
    src.per_core.assign(4, 12.5f);
    for (auto& h : src.core_histories) h.resize(2, 20.0f);
    src.total_history = {10.0f}; // exactly one sample
    RenderCpuFrame(src);
    ValidateDrawData();
    // Grow the ring between frames (first-tick fill-up path).
    src.total_history.resize(50, 30.0f);
    for (auto& h : src.core_histories) h.resize(50, 40.0f);
    RenderCpuFrame(src);
    ValidateDrawData();
    src.total_history.resize(300, 35.0f);
    for (auto& h : src.core_histories) h.resize(300, 45.0f);
    RenderCpuFrame(src);
    ValidateDrawData();
    CHECK(CountNonFiniteVertices() == 0);
    CHECK(CountCellWindows() == 4);
}

TEST_CASE("mixed: half the cores empty, half negative-current") {
    HeadlessUi ui{1920.0f, 1080.0f};
    StubSource src{8};
    src.total_percent = 55.0f;
    src.load_1 = 2.5f;
    for (int c = 0; c < 4; ++c) {
        auto& h = src.core_histories[static_cast<size_t>(c)];
        h.resize(100, static_cast<float>(c * 20));
    } // cores 4..7 keep empty histories
    src.per_core = {10.0f, 20.0f, 30.0f, 40.0f, -1.0f, -1.0f,
                    std::numeric_limits<float>::quiet_NaN(), 80.0f};
    src.total_history.resize(100, 50.0f);
    RunCpuFrames(src, 2);
    CHECK(CountCellWindows() == 8);
    CHECK(CountNonFiniteVertices() == 0);
}

TEST_CASE("transition: CoreCount 0 -> 8 mid-session renders both states") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src{0}; // first tick: no cores yet
    RenderCpuFrame(src);
    ValidateDrawData();
    CHECK(CountCellWindows() == 0);
    src.SetCores(8); // collector came up
    src.PopulateValid();
    RunCpuFrames(src, 3);
    CHECK(CountCellWindows() == 8);
    CHECK(CountNonFiniteVertices() == 0);
}

// ---------------------------------------------------------------------------
// Widget layer (issue #9): history_graph with hostile data, drawn directly.
// ---------------------------------------------------------------------------
TEST_CASE("widget: sanitize helpers remap sentinels per the data contract") {
    // Line mode: invalid -> NaN gap, leading run hold-filled with the first
    // valid value (renderer anchor safety).
    const float src[] = {-1.0f,
                         50.0f,
                         std::numeric_limits<float>::quiet_NaN(),
                         120.0f,
                         25.0f};
    float dst[5] = {0.0f};
    REQUIRE(om::ui::widgets::SanitizeLineSamples(src, 5, 0.0f, 100.0f, dst) == 5);
    CHECK(dst[0] == 50.0f);    // leading sentinel hold-filled
    CHECK(dst[1] == 50.0f);    // valid passes
    CHECK(std::isnan(dst[2])); // NaN sentinel -> gap
    CHECK(std::isnan(dst[3])); // above the fixed range -> gap
    CHECK(dst[4] == 25.0f);
    // All-invalid input stays all-NaN (renders nothing, never fabricates).
    const float bad[] = {-1.0f, std::numeric_limits<float>::quiet_NaN()};
    float dst2[2] = {1.0f, 2.0f};
    om::ui::widgets::SanitizeLineSamples(bad, 2, 0.0f, 100.0f, dst2);
    CHECK(std::isnan(dst2[0]));
    CHECK(std::isnan(dst2[1]));
    // Fill mode: sentinel -> baseline (invisible zero-area fill), above the
    // fixed range -> range max, valid passes through.
    float dst3[5] = {0.0f};
    om::ui::widgets::SanitizeFillSamples(src, 5, 0.0f, 100.0f, 0.0f, dst3);
    CHECK(dst3[0] == 0.0f);
    CHECK(dst3[1] == 50.0f);
    CHECK(dst3[2] == 0.0f);
    CHECK(dst3[3] == 100.0f);
    CHECK(dst3[4] == 25.0f);
    // Auto-scale validity window: negatives stay sentinels (no negative axis
    // ranges from -1 entries) while finite values have no upper bound. The
    // leading sentinel is hold-filled with the first valid value (renderer
    // anchor safety), so it reads 7.5 rather than NaN.
    const float src4[] = {-1.0f, 7.5f, 250.0f};
    float dst4[3] = {0.0f};
    om::ui::widgets::SanitizeLineSamples(
        src4, 3, 0.0f, std::numeric_limits<float>::infinity(), dst4);
    CHECK(dst4[0] == 7.5f); // hold-filled leading run
    CHECK(dst4[1] == 7.5f);
    CHECK(dst4[2] == 250.0f);
}

TEST_CASE("widget: history_graph sanitizes sentinel line + filled series") {
    HeadlessUi ui{1080.0f, 600.0f};
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("widget_test", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    const float hostile[] = {-1.0f,  50.0f,  std::numeric_limits<float>::quiet_NaN(),
                             120.0f, -0.5f,  25.0f,  std::numeric_limits<float>::infinity(),
                             75.0f};
    std::vector<om::ui::widgets::GraphSeries> series;
    series.push_back(om::ui::widgets::GraphSeries{
        .label = "line",
        .samples = hostile,
        .count = 8,
        .color = ImVec4(0.3f, 0.8f, 0.9f, 1.0f),
        .filled = false});
    series.push_back(om::ui::widgets::GraphSeries{
        .label = "fill",
        .samples = hostile,
        .count = 8,
        .color = ImVec4(0.3f, 0.8f, 0.9f, 0.5f),
        .filled = true});
    om::ui::widgets::DrawHistoryGraph("##hostile", series, {.y_unit = "%"});
    // Auto-scale over the same hostile data: negatives are sentinels per the
    // IDataSource convention, so the fitted range must never go below zero.
    om::ui::widgets::DrawHistoryGraph("##hostile_auto", series,
                                      {.y_unit = "%", .auto_scale = true});
    ImGui::End();
    ImGui::Render();
    ValidateDrawData();
    CHECK(CountNonFiniteVertices() == 0);
}

TEST_CASE("widget: core grid empty state draws placeholder, no cells") {
    HeadlessUi ui{1080.0f, 600.0f};
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("widget_test2", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    om::ui::widgets::CoreGridConfig cfg{}; // core_count = 0, null palette
    om::ui::widgets::DrawCoreGrid("##grid_empty", cfg);
    // With a palette the placeholder text renders (still no cells).
    const om::ui::ThemeColors colors = om::ui::DarkTheme();
    cfg.colors = &colors;
    cfg.core_count = 0;
    om::ui::widgets::DrawCoreGrid("##grid_empty2", cfg);
    ImGui::End();
    ImGui::Render();
    ValidateDrawData();
    CHECK(CountCellWindows() == 0);
    CHECK(CountNonFiniteVertices() == 0);
}

// ---------------------------------------------------------------------------
// Grid scroll behavior (user spec 2026-12-23): cells keep the target aspect
// and are NOT compressed to fit; when the rows overflow the region the
// HOSTING child window ("##cpu_grid") scrolls. ScrollMax.y (recomputed every
// End()) is exactly "how much content lies beyond the visible band".
// ---------------------------------------------------------------------------
TEST_CASE("grid: 8 cores fit the portrait band; overflow cores scroll") {
    // Portrait phone: 8 cores as 2x4 fit the grid band without scrolling.
    {
        HeadlessUi ui{1080.0f, 1920.0f};
        StubSource src{8};
        src.PopulateValid();
        RunCpuFrames(src, 2);
        CHECK(CountCellWindows() == 8);
        ImGuiWindow* grid = FindGridWindow();
        REQUIRE(grid != nullptr);
        CHECK(grid->ScrollMax.y == doctest::Approx(0.0f)); // fits, no scroll
        CHECK(CountNonFiniteVertices() == 0);
    }
    // Landscape phone: 24 cores as 2x12 in the short wide band MUST overflow
    // into a scrollable list (never compressed cells, never dropped cores).
    {
        HeadlessUi ui{1920.0f, 1080.0f};
        StubSource src{24};
        src.PopulateValid();
        RunCpuFrames(src, 2);
        CHECK(CountCellWindows() == 24); // every core still has a cell
        ImGuiWindow* grid = FindGridWindow();
        REQUIRE(grid != nullptr);
        CHECK(grid->ScrollMax.y > 0.0f); // content beyond the band -> scrolls
        CHECK(CountNonFiniteVertices() == 0);
    }
}

// ---------------------------------------------------------------------------
// Cell frequency readings (user spec 2026-12-23): each cell shows the core's
// current MHz from the additive per_core_freq_mhz field. Sentinels and
// non-finite values degrade to "-" (SPEC §7) and never reach vertices.
// ---------------------------------------------------------------------------
TEST_CASE("cells: frequency readings render, sentinels and NaN safe") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src{8};
    src.PopulateValid();
    // Mix healthy readings with every sentinel flavor.
    src.SetCoreFreq(2, -1.0f);                            // unavailable
    src.SetCoreFreq(3, std::numeric_limits<float>::quiet_NaN());
    src.SetCoreFreq(4, std::numeric_limits<float>::infinity());
    src.SetCoreFreq(5, 0.0f);                             // zero is valid
    RunCpuFrames(src, 2);
    CHECK(CountCellWindows() == 8);
    CHECK(CountNonFiniteVertices() == 0);
    ValidateDrawData();

    // A frequency span SHORTER than the core count (adapter degradation):
    // the missing slots render "-", never garbage or an overrun.
    src.per_core_freq.resize(4);
    RunCpuFrames(src, 2);
    CHECK(CountCellWindows() == 8);
    CHECK(CountNonFiniteVertices() == 0);
    ValidateDrawData();
}

} // TEST_SUITE("cpu tab (headless)")

#endif // OM_UI_TAB_TESTS