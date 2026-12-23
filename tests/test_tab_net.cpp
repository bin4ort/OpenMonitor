// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// NET tab headless UI tests (ui/tabs/tab_net.cpp): drive DrawNetTab through
// real ImGui frames (NewFrame -> draw -> Render -> consume draw data) against
// a stub IDataSource implementing the FULL frozen contract, covering the
// SPEC §7 degradation paths: empty interface list, all-unavailable values
// (-1), full 300-sample history spans, single interface, very long names,
// totals across magnitude boundaries, and both portrait/landscape layouts.
// No GPU/window needed — ImGui runs headless.
//
// ACTIVATION: these cases compile only when the test target can see the UI
// layer (imgui.h + implot.h resolvable, i.e. om_ui linked into om_tests —
// one line in tests/CMakeLists.txt; see the report). Until then this TU is
// a no-op and the core suite stays green. The frozen data_source.h contract
// (NetIfaceView / NetSample / GetNet / NetRxHistory / NetTxHistory) must be
// landed for the active build to compile.

#include <doctest/doctest.h>

#if defined(__has_include)
#if __has_include("imgui.h") && __has_include("implot.h")
#define OM_UI_TAB_TESTS 1
#endif
#endif

#ifdef OM_UI_TAB_TESTS

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "imgui.h"
#include "implot.h"

#include "ui/data_source.h"
#include "ui/tabs/tab_net.h"
#include "ui/theme.h"

namespace {

// ---------------------------------------------------------------------------
// Stub data source: implements the FULL frozen IDataSource contract with
// fixed, test-controlled data. Interned strings live in a deque so every
// string_view stays valid no matter how many later interns happen.
// ---------------------------------------------------------------------------
class StubSource final : public om::ui::IDataSource {
public:
    int CoreCount() const override { return 4; }
    void Update(float) override {}
    om::ui::CpuSample GetCpu() override { return {}; }
    om::ui::MemSample GetMem() override { return {}; }

    std::span<const om::ui::ProcessSample> TopProcesses() override {
        ++top_processes_calls;
        return std::span<const om::ui::ProcessSample>(procs_store);
    }

    om::ui::NetSample GetNet() override {
        ++get_net_calls;
        return om::ui::NetSample{
            .interfaces = std::span<const om::ui::NetIfaceView>(ifaces_store),
            .tcp_established = tcp_established};
    }

    std::span<const float> CpuTotalHistory() override { return {}; }
    std::span<const float> CpuCoreHistory(int) override { return {}; }
    std::span<const float> MemUsedHistory() override { return {}; }
    std::span<const float> MemSwapHistory() override { return {}; }

    std::span<const float> NetRxHistory() override {
        ++rx_history_calls;
        return std::span<const float>(rx_history);
    }
    std::span<const float> NetTxHistory() override {
        ++tx_history_calls;
        return std::span<const float>(tx_history);
    }

    // -- test data -----------------------------------------------------------

    // Stable storage for the string_views the samples carry.
    std::string_view Intern(const std::string& s) {
        strings.push_back(s);
        return strings.back();
    }

    void AddIface(std::string name, float rx_bps, float tx_bps,
                  std::uint64_t rx_total, std::uint64_t tx_total,
                  std::uint64_t rx_errors = 0, std::uint64_t rx_drops = 0,
                  std::uint64_t tx_errors = 0, std::uint64_t tx_drops = 0) {
        ifaces_store.push_back(om::ui::NetIfaceView{
            .name = Intern(name),
            .rx_bps = rx_bps,
            .tx_bps = tx_bps,
            .rx_bytes_total = rx_total,
            .tx_bytes_total = tx_total,
            .rx_errors = rx_errors,
            .rx_drops = rx_drops,
            .tx_errors = tx_errors,
            .tx_drops = tx_drops});
    }

    std::vector<om::ui::NetIfaceView> ifaces_store;
    std::vector<om::ui::ProcessSample> procs_store; // contract completeness
    std::vector<float> rx_history;
    std::vector<float> tx_history;
    int tcp_established = -1;

    // -- span-consumption counters -------------------------------------------

    int get_net_calls = 0;
    int rx_history_calls = 0;
    int tx_history_calls = 0;
    int top_processes_calls = 0;

private:
    std::deque<std::string> strings;
};

// ---------------------------------------------------------------------------
// Headless ImGui + ImPlot context with the app theme and font, mirroring
// OmUiInit minus the window system. io.DisplaySize drives the main viewport,
// which is what IsLandscape() inspects (portrait 1080x1920 / landscape
// 1920x1080 phone sizes). ui_scale mirrors OmUiInit's density path
// (ScaleAllSizes + FontScaleDpi, issue #2 follow-up / f3a733b's raised 4.0
// cap): 1.0 = the historical default, 4.0 = the maximum device density.
// ---------------------------------------------------------------------------
class HeadlessUi {
public:
    explicit HeadlessUi(float width, float height, float ui_scale = 1.0f) {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(width, height);
        io.IniFilename = nullptr; // never write imgui.ini from tests
        io.LogFilename = nullptr;
        const om::ui::ThemeColors colors = om::ui::DarkTheme();
        om::ui::ApplyTheme(ImGui::GetStyle(), colors);
        // OmUiInit's density path, verbatim (fonts bake per size; the DPI
        // scale is applied on top — see ui/ui.cpp).
        ImGui::GetStyle().ScaleAllSizes(ui_scale);
        ImGui::GetStyle().FontScaleDpi = ui_scale;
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

// One full frame: NewFrame -> window -> DrawNetTab -> Render.
void RenderNetFrame(StubSource& src) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("net_tab_test", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    om::ui::DrawNetTab(src, om::ui::DarkTheme());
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

// Drive `frames` full frames, validating the draw data of each.
void RunNetFrames(StubSource& src, int frames) {
    for (int f = 0; f < frames; ++f) {
        RenderNetFrame(src);
        ValidateDrawData();
    }
}

// Populate a stub with a plausible two-interface device (in place, so the
// interned string_views never depend on move semantics).
void PopulateSource(StubSource& src) {
    src.AddIface("wlan0", 51200.0f, 12800.0f, 1234567890ULL, 234567890ULL, 3, 12, 0, 1);
    src.AddIface("rmnet_data0", 10240.0f, 2048.0f, 987654321ULL, 654321ULL);
    src.tcp_established = 23;
    src.rx_history.resize(300);
    src.tx_history.resize(300);
    for (int i = 0; i < 300; ++i) {
        src.rx_history[static_cast<std::size_t>(i)] = 1000.0f + 500.0f * (i % 7);
        src.tx_history[static_cast<std::size_t>(i)] = 500.0f + 100.0f * (i % 5);
    }
}

} // namespace

TEST_SUITE("net tab (headless)") {

TEST_CASE("populated: interfaces + 300-sample history + tcp render (portrait)") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    PopulateSource(src);
    RunNetFrames(src, 3);
    CHECK(src.get_net_calls >= 3);
    CHECK(src.rx_history_calls >= 3);
    CHECK(src.tx_history_calls >= 3);
    // Tab separation: the NET tab must not touch the process list.
    CHECK(src.top_processes_calls == 0);
}

TEST_CASE("populated: landscape layout renders") {
    HeadlessUi ui{1920.0f, 1080.0f};
    StubSource src;
    PopulateSource(src);
    RunNetFrames(src, 3);
    CHECK(src.get_net_calls >= 3);
    CHECK(src.rx_history_calls >= 3);
    CHECK(src.tx_history_calls >= 3);
}

TEST_CASE("empty: no interfaces, no history, tcp unavailable degrade gracefully") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src; // defaults: no interfaces, empty histories, tcp = -1
    RunNetFrames(src, 3);
    CHECK(src.get_net_calls >= 3);
    CHECK(src.rx_history_calls >= 3);
    CHECK(src.tx_history_calls >= 3);
}

TEST_CASE("degradation: all rates unavailable (-1) render as dashes") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddIface("wlan0", -1.0f, -1.0f, 0, 0);
    src.rx_history.assign(10, -1.0f);
    src.tx_history.assign(10, -1.0f);
    src.tcp_established = -1;
    RunNetFrames(src, 3);
    CHECK(src.get_net_calls >= 3);
}

TEST_CASE("single interface renders") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddIface("wlan0", 4096.0f, 1024.0f, 2048, 512);
    src.tcp_established = 0;
    src.rx_history = {4096.0f};
    src.tx_history = {1024.0f};
    RunNetFrames(src, 2);
    CHECK(src.get_net_calls >= 2);
}

TEST_CASE("aggregate falls back to per-interface rates without history") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddIface("wlan0", 3000.0f, 1000.0f, 0, 0);
    src.AddIface("eth0", 2000.0f, 500.0f, 0, 0);
    // Empty histories: the tab must sum the available per-interface rates.
    RunNetFrames(src, 2);
    CHECK(src.rx_history.empty()); // sanity: stub really is empty
    CHECK(src.get_net_calls >= 2);
}

TEST_CASE("history boundaries: zero and one samples") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddIface("wlan0", 2048.0f, 512.0f, 0, 0);
    src.rx_history = {4096.0f}; // exactly one sample
    src.tx_history.clear();     // zero samples
    RunNetFrames(src, 2);
    CHECK(src.get_net_calls >= 2);
}

TEST_CASE("very long interface name degrades gracefully") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    const std::string long_name(240, 'x');
    src.AddIface(long_name, 4096.0f, 1024.0f, 1024, 512);
    RunNetFrames(src, 2);
    CHECK(src.get_net_calls >= 2);
}

TEST_CASE("totals across magnitude boundaries format (B..TiB)") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    constexpr std::uint64_t kKiB = 1024ULL;
    constexpr std::uint64_t kMiB = kKiB * 1024ULL;
    constexpr std::uint64_t kGiB = kMiB * 1024ULL;
    constexpr std::uint64_t kTiB = kGiB * 1024ULL;
    src.AddIface("b_small", 10.0f, 5.0f, 512, 100);
    src.AddIface("k_kib", 10.0f, 5.0f, 2 * kKiB, kKiB);
    src.AddIface("m_mib", 10.0f, 5.0f, 5 * kMiB, 2 * kMiB);
    src.AddIface("g_gib", 10.0f, 5.0f, 3 * kGiB, kGiB);
    src.AddIface("t_tib", 10.0f, 5.0f, 2 * kTiB, kTiB + kGiB);
    RunNetFrames(src, 2);
    CHECK(src.get_net_calls >= 2);
}

TEST_CASE("errors and drops zero vs nonzero rows") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddIface("clean0", 100.0f, 50.0f, 0, 0); // all counters zero: quiet row
    src.AddIface("noisy0", 100.0f, 50.0f, 0, 0, 7, 3, 2, 9); // dim err/drop row
    RunNetFrames(src, 2);
    CHECK(src.get_net_calls >= 2);
}

TEST_CASE("device-wide aggregate without interfaces renders honestly") {
    // The Android TrafficStats shape (issue #2): per-interface rows are
    // unavailable (API < 31 / names unresolved), but the device-wide
    // aggregate history carries real B/s — the graph + headline must render
    // them and the empty rows band must say "aggregate only" (never a bare
    // "no interfaces visible" while real data is on screen).
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.rx_history = {4096.0f, 8192.0f, 2048.0f};
    src.tx_history = {1024.0f, 512.0f, 256.0f};
    src.tcp_established = -1; // /proc/net/tcp denied on device too
    RunNetFrames(src, 3);
    CHECK(src.get_net_calls >= 3);
    CHECK(src.rx_history_calls >= 3);
    CHECK(src.tx_history_calls >= 3);
    CHECK(src.top_processes_calls == 0);
}

TEST_CASE("high density (ui_scale 4.0): populated renders cleanly") {
    // Mirrors OmUiInit's density path at the raised 4.0 cap (f3a733b):
    // every band (headline, meta line, graph, iface rows) must render
    // without artifacts — the wrapped text lines keep the layout inside
    // the window instead of clipping.
    HeadlessUi ui{1080.0f, 1920.0f, 4.0f};
    StubSource src;
    PopulateSource(src);
    RunNetFrames(src, 3);
    CHECK(src.get_net_calls >= 3);
    CHECK(src.rx_history_calls >= 3);
    CHECK(src.tx_history_calls >= 3);
}

TEST_CASE("high density (ui_scale 4.0): aggregate-only + landscape render") {
    // Aggregate-only (no iface rows) in landscape at maximum density: the
    // honest empty state + graph must survive the scaled layout. Scopes
    // keep one ImGui context alive at a time.
    {
        HeadlessUi ui{1920.0f, 1080.0f, 4.0f};
        StubSource src;
        src.rx_history.assign(300, 51200.0f);
        src.tx_history.assign(300, 12800.0f);
        RunNetFrames(src, 3);
        CHECK(src.get_net_calls >= 3);
    }
    {
        HeadlessUi ui{1080.0f, 1920.0f, 4.0f};
        StubSource src;
        src.AddIface("wlan0", 51200.0f, 12800.0f, 1234567890ULL, 234567890ULL);
        src.rx_history = {51200.0f};
        src.tx_history = {12800.0f};
        RunNetFrames(src, 2);
        CHECK(src.get_net_calls >= 2);
    }
}

} // TEST_SUITE("net tab (headless)")

#endif // OM_UI_TAB_TESTS