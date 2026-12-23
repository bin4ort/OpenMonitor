// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// PROC tab headless UI tests (ui/tabs/tab_proc.cpp): drive DrawProcTab
// through real ImGui frames (NewFrame -> draw -> Render -> consume draw
// data). The PROC tab degrades to a centered "not supported" note on Android
// (an unprivileged app can only enumerate its own UID — SPEC §7.4), so these
// cases verify the note renders gracefully in both orientations and that the
// tab consumes no process/net data (it renders no list).
// No GPU/window needed — ImGui runs headless.
//
// (Naming note: tests/test_proc.cpp is the core process-collector suite; this
// file follows the parallel test_tab_net.cpp convention for the PROC tab UI.)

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
// Stub data source: implements the FULL frozen IDataSource contract. The
// PROC tab no longer consumes process/net data (it renders a centered note),
// so the span-consumption counters double as a regression check that the tab
// stays decoupled from the other tabs' data.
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
    // Something must have been drawn (the centered note guarantees it).
    CHECK(total_verts > 0);
}

// Drive `frames` full frames, validating the draw data of each.
void RunProcFrames(StubSource& src, int frames) {
    for (int f = 0; f < frames; ++f) {
        RenderProcFrame(src);
        ValidateDrawData();
    }
}

} // namespace

TEST_SUITE("proc tab (headless)") {

TEST_CASE("unsupported note renders gracefully (portrait)") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    RunProcFrames(src, 3);
    // The tab renders a centered note, not a list: it must not consume
    // process data, and must stay decoupled from the net tabs' data.
    CHECK(src.top_processes_calls == 0);
    CHECK(src.get_net_calls == 0);
    CHECK(src.rx_history_calls == 0);
    CHECK(src.tx_history_calls == 0);
}

TEST_CASE("unsupported note renders gracefully (landscape)") {
    HeadlessUi ui{1920.0f, 1080.0f};
    StubSource src;
    RunProcFrames(src, 3);
    CHECK(src.top_processes_calls == 0);
}

} // TEST_SUITE("proc tab (headless)")

#endif // OM_UI_TAB_TESTS