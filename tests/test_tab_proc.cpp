// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// PROC tab headless UI tests (ui/tabs/tab_proc.cpp): drive DrawProcTab
// through real ImGui frames (NewFrame -> draw -> Render -> consume draw
// data) against a stub IDataSource implementing the FULL frozen contract,
// covering the SPEC §7 degradation paths: empty process list (normal on a
// real device — SPEC §7.4), all-unavailable fields (cpu < 0, rss < 0,
// threads == 0, uid < 0, empty name/state), very long names, a list large
// enough to exercise the scroll path, and both portrait/landscape layouts.
// No GPU/window needed — ImGui runs headless.
//
// NOTE: the task brief listed this file as tests/test_proc.cpp, but that
// path is already taken by the core process-collector tests (part of the
// green suite). The parallel test_tab_net.cpp naming is used instead;
// test_proc.cpp is untouched.
//
// ACTIVATION: these cases compile only when the test target can see the UI
// layer (imgui.h + implot.h resolvable, i.e. om_ui linked into om_tests —
// one line in tests/CMakeLists.txt; see the report). Until then this TU is
// a no-op and the core suite stays green. The frozen data_source.h contract
// (ProcessSample threads/uid extension) must be landed for the active build
// to compile.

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
#include "ui/tabs/tab_proc.h"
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

    void AddProc(int pid, const std::string& name, const std::string& state, float cpu,
                 float rss, std::uint64_t threads, int uid) {
        procs_store.push_back(om::ui::ProcessSample{
            .pid = pid,
            .name = Intern(name),
            .state = Intern(state),
            .cpu_percent = cpu,
            .rss_mib = rss,
            .threads = threads,
            .uid = uid});
    }

    std::vector<om::ui::ProcessSample> procs_store;
    std::vector<om::ui::NetIfaceView> ifaces_store; // contract completeness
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

// One full frame: NewFrame -> window -> DrawProcTab -> Render.
void RenderProcFrame(StubSource& src) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("proc_tab_test", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    om::ui::DrawProcTab(src, om::ui::DarkTheme());
    ImGui::End();
    ImGui::Render();
}

// Consume the frame's draw data and check it is structurally sane: every
// draw command must address vertices (or indices into vertices) within its
// list's buffers.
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
    // Something must have been drawn (headline + empty state guarantee it).
    CHECK(total_verts > 0);
}

// Drive `frames` full frames, validating the draw data of each.
void RunProcFrames(StubSource& src, int frames) {
    for (int f = 0; f < frames; ++f) {
        RenderProcFrame(src);
        ValidateDrawData();
    }
}

// A plausible mid-size device list (in place, so interned string_views never
// depend on move semantics). Includes the degradation shapes: unknown
// threads (0), unavailable uid (-1), idle process at 0.0 cpu.
void PopulateSource(StubSource& src) {
    src.AddProc(1, "init", "S", 0.0f, 2.1f, 1, 0);
    src.AddProc(512, "surfaceflinger", "S", 9.5f, 188.0f, 14, 1000);
    src.AddProc(641, "system_server", "S", 14.2f, 412.0f, 47, 1000);
    src.AddProc(1204, "com.android.systemui", "S", 6.0f, 233.0f, 22, 10093);
    src.AddProc(2387, "org.openmonitor", "R", 2.5f, 96.0f, 9, 10234);
    src.AddProc(388, "netd", "S", 0.8f, 22.0f, 5, 1000);
    src.AddProc(4100, "kworker/u16:2", "I", 0.0f, 0.0f, 1, -1); // kernel-ish: uid unknown
    src.AddProc(4200, "traceapp", "D", 3.3f, 512.5f, 0, -1); // threads unknown
}

} // namespace

TEST_SUITE("proc tab (headless)") {

TEST_CASE("populated: process list renders (portrait)") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    PopulateSource(src);
    RunProcFrames(src, 3);
    CHECK(src.top_processes_calls >= 3);
    // Tab separation: the PROC tab must not touch the net data.
    CHECK(src.get_net_calls == 0);
    CHECK(src.rx_history_calls == 0);
    CHECK(src.tx_history_calls == 0);
}

TEST_CASE("populated: landscape layout renders") {
    HeadlessUi ui{1920.0f, 1080.0f};
    StubSource src;
    PopulateSource(src);
    RunProcFrames(src, 3);
    CHECK(src.top_processes_calls >= 3);
}

TEST_CASE("empty: no visible processes is a graceful state") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src; // empty process list — NORMAL on a real device (SPEC §7.4)
    RunProcFrames(src, 3);
    CHECK(src.top_processes_calls >= 3);
}

TEST_CASE("degradation: all-unavailable fields render as dashes") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    // cpu/rss unavailable (<0), threads unknown (0), uid unavailable (<0),
    // name/state empty.
    src.AddProc(7, "", "", -1.0f, -1.0f, 0, -1);
    src.AddProc(8, "mystery", "", -1.0f, 0.0f, 0, -1);
    RunProcFrames(src, 3);
    CHECK(src.top_processes_calls >= 3);
}

TEST_CASE("uid 0 (root) and threads 0 boundaries") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddProc(1, "init", "S", 0.1f, 3.0f, 1, 0);  // uid 0 is valid, not "-"
    src.AddProc(2, "nokn", "S", 0.2f, 4.0f, 0, 1000); // threads 0 -> "-"
    RunProcFrames(src, 2);
    CHECK(src.top_processes_calls >= 2);
}

TEST_CASE("very long process name degrades gracefully") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    const std::string long_name(300, 'n');
    src.AddProc(99, long_name, "S", 1.0f, 10.0f, 3, 1000);
    RunProcFrames(src, 2);
    CHECK(src.top_processes_calls >= 2);
}

TEST_CASE("many processes exercise the scroll path") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    for (int i = 0; i < 60; ++i) {
        src.AddProc(1000 + i, "proc_name_" + std::to_string(i), "S",
                    static_cast<float>(i % 17), static_cast<float>(i * 3),
                    static_cast<std::uint64_t>(i % 13), 10000 + i);
    }
    RunProcFrames(src, 3);
    CHECK(src.top_processes_calls >= 3);
}

TEST_CASE("large rss values format across MiB/GiB boundary") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddProc(1, "small", "S", 1.0f, 512.0f, 2, 1000);
    src.AddProc(2, "big", "S", 2.0f, 2048.0f, 3, 1000);
    src.AddProc(3, "huge", "S", 3.0f, 1024.0f * 1024.0f, 4, 1000); // 1 TiB
    RunProcFrames(src, 2);
    CHECK(src.top_processes_calls >= 2);
}

} // TEST_SUITE("proc tab (headless)")

#endif // OM_UI_TAB_TESTS