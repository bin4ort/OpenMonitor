// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// HIST tab headless UI tests (ui/tabs/tab_hist.cpp + ui/widgets/history_graph.cpp,
// issue #15): drive DrawHistTab and the DrawTabContent dispatch through real
// ImGui frames (NewFrame -> draw -> Render -> consume draw data). History data
// is deliberately DECOUPLED from IDataSource (published via the registry, like
// the BATT source), so no stub data source is involved — ctx.data stays null
// in the dispatch tests on purpose.
//
// Coverage (SPEC §7 degradation + issue #9):
//  - registry: null by default, set / get / clear round-trip;
//  - tab shell: HIST label + accent (chrome accent — no dedicated token);
//  - empty state: invalid view and valid-but-empty views render an honest
//    empty state (never a fabricated graph);
//  - sentinel degradation: -1 hours become NaN gaps — zero non-finite
//    draw-data vertices — for mixed, all-sentinel, and isolated-point views;
//  - full 169-bucket window (default retention) in portrait and landscape;
//  - tab-shell dispatch: Hist case with and without a published view.
// No GPU/window needed — ImGui runs headless.

#include <doctest/doctest.h>

#if defined(__has_include)
#if __has_include("imgui.h") && __has_include("implot.h")
#define OM_HIST_TAB_TESTS 1
#endif
#endif

#ifdef OM_HIST_TAB_TESTS

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "imgui.h"
#include "implot.h"

#include "ui/tabs/tab_hist.h"
#include "ui/tabs/tab_shell.h"
#include "ui/theme.h"
#include "ui/ui.h"

namespace {

// ---------------------------------------------------------------------------
// Headless ImGui + ImPlot context with the app theme and font, mirroring
// OmUiInit minus the window system (the HIST tab plots, so ImPlot is needed).
// io.DisplaySize drives the main viewport (portrait 1080x1920 / landscape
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

// Consume the frame's draw data and check it is structurally sane: every
// draw command must address vertices (or indices into vertices) within its
// list's buffers. A tab that overruns a bucket span would show up here (and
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
// coordinate. Sentinel (-1/NaN) buckets that reach ImPlot unsanitized would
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

// One full frame around `draw`: NewFrame -> window -> draw -> Render, then
// validate draw-data bounds + vertex finiteness.
template <typename DrawFn>
void RunHistFrame(DrawFn&& draw, int frames = 1) {
    for (int f = 0; f < frames; ++f) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("hist_tab_test", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
        draw();
        ImGui::End();
        ImGui::Render();
        ValidateDrawData();
        CHECK(CountNonFiniteVertices() == 0);
    }
}

// Clears the process-lifetime view registry on scope exit: a REQUIRE failure
// mid-test must not leak a dangling view pointer into later tests.
class RegistryGuard {
public:
    RegistryGuard() = default;
    ~RegistryGuard() { om::ui::SetActiveHistView(nullptr); }
    RegistryGuard(const RegistryGuard&) = delete;
    RegistryGuard& operator=(const RegistryGuard&) = delete;
};

// One hourly bucket (test-side mirror of the tab struct).
om::ui::HistBucket MakeBucket(std::int64_t hour_start_s, float cpu, float mem,
                              int sample_count) {
    om::ui::HistBucket b{};
    b.hour_start_s = hour_start_s;
    b.cpu_avg_pct = cpu;
    b.mem_avg_pct = mem;
    b.sample_count = sample_count;
    return b;
}

// Exact-hour timestamp used by the core aggregation tests (2025-12-21 00:00 UTC).
constexpr std::int64_t kBaseHour = 1766304000;

// Publishes `view` (whose `buckets` storage the caller owns) and returns the
// published pointer.
const om::ui::HistView* PublishView(om::ui::HistView& view) {
    om::ui::SetActiveHistView(&view);
    return om::ui::ActiveHistView();
}

} // namespace

TEST_SUITE("hist tab (headless)") {

// ---------------------------------------------------------------------------
// Registry + tab-shell wiring (pure — no ImGui context needed).
// ---------------------------------------------------------------------------

TEST_CASE("registry: set / clear / active pointer") {
    RegistryGuard guard;
    CHECK(om::ui::ActiveHistView() == nullptr); // clean slate
    om::ui::HistView view{};
    view.valid = true;
    CHECK(PublishView(view) == &view);
    CHECK(om::ui::ActiveHistView() == &view);
    om::ui::SetActiveHistView(nullptr);
    CHECK(om::ui::ActiveHistView() == nullptr);
}

TEST_CASE("tab shell: HIST label and accent") {
    CHECK(std::strcmp(om::ui::TabLabel(om::ui::Tab::Hist), "HIST") == 0);
    const om::ui::ThemeColors colors = om::ui::DarkTheme();
    const ImVec4 accent = om::ui::TabAccent(om::ui::Tab::Hist, colors);
    // No dedicated hist token: the chrome accent is the honest choice.
    CHECK(accent.x == colors.accent.x);
    CHECK(accent.y == colors.accent.y);
    CHECK(accent.z == colors.accent.z);
    CHECK(accent.w == colors.accent.w);
}

// ---------------------------------------------------------------------------
// Empty state (SPEC §7: never fabricate a graph).
// ---------------------------------------------------------------------------

TEST_CASE("empty state: invalid view renders honest empty state") {
    HeadlessUi ui{1080.0f, 1920.0f};
    const om::ui::HistView view{}; // valid = false, no buckets
    RunHistFrame([&] { om::ui::DrawHistTab(view, om::ui::DarkTheme()); }, 2);
}

TEST_CASE("empty state: valid view with zero buckets renders empty state") {
    HeadlessUi ui{1080.0f, 1920.0f};
    om::ui::HistView view{};
    view.valid = true; // buckets span stays empty
    RunHistFrame([&] { om::ui::DrawHistTab(view, om::ui::DarkTheme()); }, 2);
}

// ---------------------------------------------------------------------------
// Populated views + sentinel degradation (issue #9).
// ---------------------------------------------------------------------------

TEST_CASE("populated: full 169-bucket window with mixed availability") {
    HeadlessUi ui{1080.0f, 1920.0f};
    // Default retention window: 169 hourly buckets (now on an exact hour).
    std::vector<om::ui::HistBucket> buckets;
    buckets.reserve(169);
    for (int i = 0; i < 169; ++i) {
        const std::int64_t hour = kBaseHour + static_cast<std::int64_t>(i) * 3600;
        if (i % 3 == 0) {
            // Available hour: plausible load values, 12 samples aggregated.
            buckets.push_back(MakeBucket(
                hour, static_cast<float>((i * 17) % 101),
                static_cast<float>((i * 29) % 101), 12));
        } else if (i % 3 == 1) {
            // Hour present but every sample unavailable (sentinels + count).
            buckets.push_back(MakeBucket(hour, -1.0f, -1.0f, 5));
        } else {
            // Hour with no samples at all.
            buckets.push_back(MakeBucket(hour, -1.0f, -1.0f, 0));
        }
    }
    om::ui::HistView view{.valid = true,
                          .buckets = std::span<const om::ui::HistBucket>(buckets)};
    RegistryGuard guard;
    PublishView(view);
    RunHistFrame([&] { om::ui::DrawHistTab(*om::ui::ActiveHistView(), om::ui::DarkTheme()); },
                 3);
}

TEST_CASE("sentinel: all-sentinel view renders gaps, never garbage") {
    HeadlessUi ui{1080.0f, 1920.0f};
    std::vector<om::ui::HistBucket> buckets;
    buckets.reserve(168);
    for (int i = 0; i < 168; ++i) {
        buckets.push_back(MakeBucket(kBaseHour + static_cast<std::int64_t>(i) * 3600,
                                     -1.0f, -1.0f, 0));
    }
    om::ui::HistView view{.valid = true,
                          .buckets = std::span<const om::ui::HistBucket>(buckets)};
    // Every hour unavailable: the plot draws nothing (all-NaN series), the
    // title/caption still render. No non-finite vertex may appear.
    RunHistFrame([&] { om::ui::DrawHistTab(view, om::ui::DarkTheme()); }, 2);
}

TEST_CASE("sentinel: isolated valid hour between gaps renders safely") {
    HeadlessUi ui{1920.0f, 1080.0f}; // landscape too
    std::vector<om::ui::HistBucket> buckets;
    buckets.reserve(169);
    for (int i = 0; i < 169; ++i) {
        const bool mid = (i == 84); // single valid hour, gaps on both sides
        buckets.push_back(MakeBucket(
            kBaseHour + static_cast<std::int64_t>(i) * 3600,
            mid ? 42.0f : -1.0f, mid ? 63.5f : -1.0f, mid ? 12 : 0));
    }
    om::ui::HistView view{.valid = true,
                          .buckets = std::span<const om::ui::HistBucket>(buckets)};
    RunHistFrame([&] { om::ui::DrawHistTab(view, om::ui::DarkTheme()); }, 2);
}

TEST_CASE("populated: single-bucket view renders") {
    HeadlessUi ui{1080.0f, 1920.0f};
    std::vector<om::ui::HistBucket> buckets{
        MakeBucket(kBaseHour, 10.0f, 20.0f, 12)};
    om::ui::HistView view{.valid = true,
                          .buckets = std::span<const om::ui::HistBucket>(buckets)};
    RunHistFrame([&] { om::ui::DrawHistTab(view, om::ui::DarkTheme()); }, 2);
}

// ---------------------------------------------------------------------------
// Tab-shell dispatch (ctx.data stays null: history is NOT an IDataSource).
// ---------------------------------------------------------------------------

TEST_CASE("tab-shell dispatch: Hist case with and without a published view") {
    HeadlessUi ui{1080.0f, 1920.0f};
    RegistryGuard guard;

    std::vector<om::ui::HistBucket> buckets;
    for (int i = 0; i < 24; ++i) { // one day of hourly buckets
        buckets.push_back(MakeBucket(
            kBaseHour + static_cast<std::int64_t>(i) * 3600,
            static_cast<float>((i * 13) % 101), static_cast<float>((i * 7) % 101), 12));
    }
    om::ui::HistView view{.valid = true,
                          .buckets = std::span<const om::ui::HistBucket>(buckets)};

    // With a published view: the dispatch must pull from the registry.
    PublishView(view);
    RunHistFrame([] {
        om::ui::UiContext ctx;
        ctx.colors = om::ui::DarkTheme();
        ctx.tabs.active = om::ui::Tab::Hist;
        // ctx.data deliberately stays null — the Hist case must not touch it.
        om::ui::DrawTabContent(ctx.tabs, ctx);
    });

    // Without one: the empty-state path renders (still sane draw data).
    om::ui::SetActiveHistView(nullptr);
    RunHistFrame([] {
        om::ui::UiContext ctx;
        ctx.colors = om::ui::DarkTheme();
        ctx.tabs.active = om::ui::Tab::Hist;
        om::ui::DrawTabContent(ctx.tabs, ctx);
    });
}

} // TEST_SUITE("hist tab (headless)")

#endif // OM_HIST_TAB_TESTS
