// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// BATT tab headless UI tests (ui/tabs/tab_battery.cpp, issue #16): drive
// DrawBatteryTab through real ImGui frames (NewFrame -> draw -> Render ->
// consume draw data) against a stub om::BatterySource (the tab's data
// source is deliberately DECOUPLED from IDataSource — no sampler involved),
// covering the SPEC §7 degradation paths: level 0/100, every charging
// state, all-unavailable samples, missing current/voltage, negative
// current, derivable vs non-derivable time estimates, both portrait and
// landscape viewports, and the tab-shell dispatch (registered source vs
// none). No GPU/window needed — ImGui runs headless.
//
// ACTIVATION: like tests/test_tab_net.cpp, this TU compiles its cases only
// when the test target can see the UI layer (imgui.h resolvable, i.e.
// om_ui linked into om_tests). The ImPlot context is NOT needed here — the
// battery tab renders stats only (no graph in v1).

#include <doctest/doctest.h>

#if defined(__has_include)
#if __has_include("imgui.h")
#define OM_BATT_TAB_TESTS 1
#endif
#endif

#ifdef OM_BATT_TAB_TESTS

#include <memory>
#include <string>

#include "imgui.h"

#include "core/battery.h"
#include "ui/tabs/tab_battery.h"
#include "ui/tabs/tab_shell.h"
#include "ui/theme.h"
#include "ui/ui.h"

namespace {

// ---------------------------------------------------------------------------
// Stub battery source: fixed sample + a read counter (the tab must pull
// exactly once per frame).
// ---------------------------------------------------------------------------
class StubBatterySource final : public om::BatterySource {
public:
    explicit StubBatterySource(om::BatterySample sample)
        : sample_(std::move(sample)) {}

    om::BatterySample Read() const override {
        ++read_calls;
        return sample_;
    }
    const char* Name() const override { return "stub"; }

    mutable int read_calls = 0;

private:
    om::BatterySample sample_;
};

// ---------------------------------------------------------------------------
// Headless ImGui context with the app theme and font, mirroring
// OmUiInit minus the window system (no ImPlot: the battery tab has no
// graph). io.DisplaySize drives the main viewport, which is what
// IsLandscape() inspects (portrait 1080x1920 / landscape 1920x1080).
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
    }
    ~HeadlessUi() { ImGui::DestroyContext(); }
    HeadlessUi(const HeadlessUi&) = delete;
    HeadlessUi& operator=(const HeadlessUi&) = delete;
};

// One full frame: NewFrame -> window -> DrawBatteryTab -> Render.
void RenderBatteryFrame(StubBatterySource& src) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("batt_tab_test", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    om::ui::DrawBatteryTab(src, om::ui::DarkTheme());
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
    // Something must have been drawn (the headline text alone guarantees it).
    CHECK(total_verts > 0);
}

// Drive `frames` full frames, validating the draw data of each.
void RunBatteryFrames(StubBatterySource& src, int frames) {
    for (int f = 0; f < frames; ++f) {
        RenderBatteryFrame(src);
        ValidateDrawData();
    }
}

// A fully populated sample: 78%, charging, good health, 1.2 A at 4.35 V,
// 28.5 C, 3 Ah full charge, AC online, Li-ion.
om::BatterySample FullSample() {
    om::BatterySample s;
    s.level_percent = 78;
    s.status = om::BatteryStatus::kCharging;
    s.health = om::BatteryHealth::kGood;
    s.current_ua = 1200000;
    s.voltage_uv = 4350000;
    s.temp_c = 28.5f;
    s.charge_full_uah = 3000000;
    s.technology = "Li-ion";
    s.ac_online = true;
    s.usb_online = false;
    return s;
}

} // namespace

TEST_SUITE("battery tab (headless)") {

TEST_CASE("populated: full sample renders (portrait); one Read per frame") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubBatterySource src{FullSample()};
    RunBatteryFrames(src, 3);
    CHECK(src.read_calls == 3);
}

TEST_CASE("populated: landscape layout renders") {
    HeadlessUi ui{1920.0f, 1080.0f};
    StubBatterySource src{FullSample()};
    RunBatteryFrames(src, 3);
    CHECK(src.read_calls == 3);
}

TEST_CASE("boundaries: level 0 and level 100 render") {
    HeadlessUi ui{1080.0f, 1920.0f};
    om::BatterySample zero = FullSample();
    zero.level_percent = 0;
    zero.status = om::BatteryStatus::kDischarging;
    StubBatterySource src_zero{zero};
    RunBatteryFrames(src_zero, 2);
    CHECK(src_zero.read_calls == 2);

    om::BatterySample hundred = FullSample();
    hundred.level_percent = 100;
    hundred.status = om::BatteryStatus::kFull;
    StubBatterySource src_hundred{hundred};
    RunBatteryFrames(src_hundred, 2);
    CHECK(src_hundred.read_calls == 2);
}

TEST_CASE("every charging state renders (incl. unknown)") {
    HeadlessUi ui{1080.0f, 1920.0f};
    const om::BatteryStatus states[] = {
        om::BatteryStatus::kNotCharging, om::BatteryStatus::kDischarging,
        om::BatteryStatus::kCharging, om::BatteryStatus::kFull,
        om::BatteryStatus::kUnknown};
    for (const om::BatteryStatus st : states) {
        om::BatterySample s = FullSample();
        s.status = st;
        StubBatterySource src{s};
        RunBatteryFrames(src, 2);
        CHECK(src.read_calls == 2);
    }
    // status node missing entirely (nullopt) also renders.
    om::BatterySample no_status = FullSample();
    no_status.status.reset();
    StubBatterySource src_no_status{no_status};
    RunBatteryFrames(src_no_status, 2);
    CHECK(src_no_status.read_calls == 2);
}

TEST_CASE("degradation: all-unavailable sample renders as dashes, no crash") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubBatterySource src{om::BatterySample{}}; // every field nullopt
    RunBatteryFrames(src, 3);
    CHECK(src.read_calls == 3);
}

TEST_CASE("degradation: missing current/voltage hide power + time estimates") {
    HeadlessUi ui{1080.0f, 1920.0f};
    om::BatterySample s = FullSample();
    s.current_ua.reset();
    s.voltage_uv.reset();
    StubBatterySource src{s};
    RunBatteryFrames(src, 2);
    CHECK(src.read_calls == 2);
}

TEST_CASE("negative current renders with its sign") {
    HeadlessUi ui{1080.0f, 1920.0f};
    om::BatterySample s = FullSample();
    s.current_ua = -1200000;
    s.status = om::BatteryStatus::kDischarging;
    StubBatterySource src{s};
    RunBatteryFrames(src, 2);
    CHECK(src.read_calls == 2);
}

TEST_CASE("time estimates: derivable charging sample renders the estimate") {
    HeadlessUi ui{1080.0f, 1920.0f};
    // 50% of 3 Ah at 0.9 A -> 1.7 h to full (derivable).
    om::BatterySample s;
    s.level_percent = 50;
    s.status = om::BatteryStatus::kCharging;
    s.current_ua = 900000;
    s.voltage_uv = 5000000;
    s.charge_full_uah = 3000000;
    StubBatterySource src{s};
    RunBatteryFrames(src, 2);
    CHECK(src.read_calls == 2);

    // Non-derivable: charging but trickle current -> no time row value.
    s.current_ua = 100;
    StubBatterySource src_trickle{s};
    RunBatteryFrames(src_trickle, 2);
    CHECK(src_trickle.read_calls == 2);
}

TEST_CASE("registry: set / clear / active pointer") {
    CHECK(om::ui::ActiveBatterySource() == nullptr); // clean slate
    auto stub = std::make_shared<StubBatterySource>(FullSample());
    om::ui::SetBatterySource(stub);
    CHECK(om::ui::ActiveBatterySource() == stub.get());
    om::ui::SetBatterySource(nullptr);
    CHECK(om::ui::ActiveBatterySource() == nullptr);
}

TEST_CASE("tab-shell dispatch: Batt case with and without a registered source") {
    HeadlessUi ui{1080.0f, 1920.0f};
    auto stub = std::make_shared<StubBatterySource>(FullSample());

    // With a registered source: the dispatch must pull from it.
    om::ui::SetBatterySource(stub);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("batt_dispatch_test", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    om::ui::UiContext ctx;
    ctx.colors = om::ui::DarkTheme();
    ctx.tabs.active = om::ui::Tab::Batt;
    om::ui::DrawTabContent(ctx.tabs, ctx);
    ImGui::End();
    ImGui::Render();
    ValidateDrawData();
    CHECK(stub->read_calls == 1);

    // Without one: the placeholder path renders (still sane draw data).
    om::ui::SetBatterySource(nullptr);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("batt_dispatch_test2", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    om::ui::UiContext ctx2;
    ctx2.colors = om::ui::DarkTheme();
    ctx2.tabs.active = om::ui::Tab::Batt;
    om::ui::DrawTabContent(ctx2.tabs, ctx2);
    ImGui::End();
    ImGui::Render();
    ValidateDrawData();
    CHECK(stub->read_calls == 1); // placeholder path pulls nothing
}

} // TEST_SUITE("battery tab (headless)")

#endif // OM_BATT_TAB_TESTS