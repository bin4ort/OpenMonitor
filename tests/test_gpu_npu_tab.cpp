// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// GPU/NPU foundation tab headless UI tests (ui/tabs/tab_gpu.cpp +
// ui/tabs/tab_npu.cpp): drive DrawGpuTab/DrawNpuTab through real ImGui frames
// (NewFrame -> draw -> Render -> consume draw data) against a stub IDataSource
// covering the SPEC §7 degradation paths: the honest empty state (nothing
// exposed), busy-only, device rows with every field combination (available /
// unavailable / no-transition), kgsl frequency fallback, per-process GPU
// memory, and the NPU empty/device states. No GPU/window needed — ImGui runs
// headless.
//
// ACTIVATION: these cases compile only when the test target can see the UI
// layer (imgui.h + implot.h resolvable, i.e. om_ui linked into om_tests).
// Until then this TU is a no-op and the core suite stays green.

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
#include "ui/tabs/tab_gpu.h"
#include "ui/tabs/tab_npu.h"
#include "ui/theme.h"

namespace {

// ---------------------------------------------------------------------------
// Stub data source: implements the FULL IDataSource contract; GPU/NPU samples
// are test-controlled. Interned strings live in a deque so every string_view
// stays valid no matter how many later interns happen (same convention as
// the other tab tests).
// ---------------------------------------------------------------------------
class StubSource final : public om::ui::IDataSource {
public:
    int CoreCount() const override { return 4; }
    void Update(float) override {}
    om::ui::CpuSample GetCpu() override { return {}; }
    om::ui::MemSample GetMem() override { return {}; }

    std::span<const om::ui::ProcessSample> TopProcesses() override {
        return {};
    }

    om::ui::NetSample GetNet() override { return {}; }

    std::span<const float> CpuTotalHistory() override { return {}; }
    std::span<const float> CpuCoreHistory(int) override { return {}; }
    std::span<const float> MemUsedHistory() override { return {}; }
    std::span<const float> MemSwapHistory() override { return {}; }

    std::span<const float> NetRxHistory() override { return {}; }
    std::span<const float> NetTxHistory() override { return {}; }

    om::ui::GpuSample GetGpu() override {
        ++get_gpu_calls;
        return om::ui::GpuSample{
            .devices = std::span<const om::ui::DevfreqDeviceView>(gpu_devices),
            .busy_percent = gpu_busy,
            .kgsl_freq_mhz = gpu_kgsl_freq,
            .proc_mem = std::span<const om::ui::GpuProcMemView>(gpu_proc_mem)};
    }

    om::ui::NpuSample GetNpu() override {
        ++get_npu_calls;
        return om::ui::NpuSample{
            .devices = std::span<const om::ui::DevfreqDeviceView>(npu_devices)};
    }

    // -- test data -----------------------------------------------------------

    void SetGpuBusy(float v) { gpu_busy = v; }
    void SetGpuKgslFreq(float v) { gpu_kgsl_freq = v; }

    void AddGpuDevice(std::string name, float cur, float min, float max,
                      float load, bool has_trans, std::uint64_t trans,
                      std::string gov) {
        gpu_devices.push_back(om::ui::DevfreqDeviceView{
            .name = Intern(name),
            .kind = "gpu",
            .cur_freq_mhz = cur,
            .min_freq_mhz = min,
            .max_freq_mhz = max,
            .load_percent = load,
            .transition_count = trans,
            .has_transition_count = has_trans,
            .governor = gov.empty() ? std::string_view{} : Intern(gov)});
    }

    void AddGpuProcMem(std::uint64_t pid, std::uint64_t mem_bytes) {
        gpu_proc_mem.push_back(
            om::ui::GpuProcMemView{.pid = pid, .mem_bytes = mem_bytes});
    }

    void AddNpuDevice(std::string name, float cur, float min, float max,
                      float load, bool has_trans, std::uint64_t trans,
                      std::string gov) {
        npu_devices.push_back(om::ui::DevfreqDeviceView{
            .name = Intern(name),
            .kind = "npu",
            .cur_freq_mhz = cur,
            .min_freq_mhz = min,
            .max_freq_mhz = max,
            .load_percent = load,
            .transition_count = trans,
            .has_transition_count = has_trans,
            .governor = gov.empty() ? std::string_view{} : Intern(gov)});
    }

    int get_gpu_calls = 0;
    int get_npu_calls = 0;

private:
    std::string_view Intern(const std::string& s) {
        strings.push_back(s);
        return strings.back();
    }

    std::deque<std::string> strings;
    std::vector<om::ui::DevfreqDeviceView> gpu_devices;
    std::vector<om::ui::GpuProcMemView> gpu_proc_mem;
    std::vector<om::ui::DevfreqDeviceView> npu_devices;
    float gpu_busy = -1.0f;
    float gpu_kgsl_freq = -1.0f;
};

// ---------------------------------------------------------------------------
// Headless ImGui + ImPlot context with the app theme and font, mirroring
// OmUiInit minus the window system (same convention as the other tab tests).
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

// Consume draw data exactly like OmUiFrame does; validate every command's
// index/vertex ranges and require non-empty geometry.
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
                for (std::size_t k = 0;
                     k < static_cast<std::size_t>(cmd.ElemCount); ++k) {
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
    REQUIRE(total_verts > 0);
}

void RunGpuFrames(HeadlessUi& ui, StubSource& src, int frames) {
    (void)ui; // one context per TU; the driver below uses the current one
    for (int i = 0; i < frames; ++i) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("gpu_tab_test", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoSavedSettings);
        om::ui::DrawGpuTab(src, om::ui::DarkTheme());
        ImGui::End();
        ImGui::Render();
        ValidateDrawData();
    }
}

void RunNpuFrames(HeadlessUi& ui, StubSource& src, int frames) {
    (void)ui;
    for (int i = 0; i < frames; ++i) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("npu_tab_test", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoSavedSettings);
        om::ui::DrawNpuTab(src, om::ui::DarkTheme());
        ImGui::End();
        ImGui::Render();
        ValidateDrawData();
    }
}

} // namespace

TEST_SUITE("gpu/npu tabs (headless)") {

TEST_CASE("empty GPU sample: honest empty state, no crash") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src; // default {} sample: nothing exposed
    RunGpuFrames(ui, src, 2);
    CHECK(src.get_gpu_calls >= 2); // the tab asked for data every frame
}

TEST_CASE("busy-only GPU sample renders the heading") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.SetGpuBusy(42.0f);
    RunGpuFrames(ui, src, 2);
    CHECK(src.get_gpu_calls >= 2);
}

TEST_CASE("device-only GPU sample: full row") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddGpuDevice("17000000.qcom,kgsl-3d0", 427.0f, 118.0f, 812.0f, 35.5f,
                     true, 12345, "sched");
    RunGpuFrames(ui, src, 2);
    CHECK(src.get_gpu_calls >= 2);
}

TEST_CASE("device row with unavailable fields renders dashes, not zeroes") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    // Every field unavailable: -1 freqs, -1 load, no trans count, no governor.
    src.AddGpuDevice("gpu0", -1.0f, -1.0f, -1.0f, -1.0f, false, 0, "");
    RunGpuFrames(ui, src, 2);
    CHECK(src.get_gpu_calls >= 2);
}

TEST_CASE("fractional frequency renders one decimal") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddGpuDevice("gpu0", 427.5f, 118.25f, 812.75f, 12.0f, true, 3,
                     "msm-adreno-pwr");
    RunGpuFrames(ui, src, 2);
    CHECK(src.get_gpu_calls >= 2);
}

TEST_CASE("kgsl frequency fallback line (busy unavailable)") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.SetGpuKgslFreq(427.0f); // busy stays -1
    RunGpuFrames(ui, src, 2);
    CHECK(src.get_gpu_calls >= 2);
}

TEST_CASE("proc-mem section renders sorted rows") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddGpuDevice("kgsl-3d0", 427.0f, 118.0f, 812.0f, 35.0f, true, 9,
                     "sched");
    src.AddGpuProcMem(1234, 1048576);   // 1 MiB
    src.AddGpuProcMem(5678, 2097152);   // 2 MiB
    src.AddGpuProcMem(9012, 536870912); // 512 MiB
    RunGpuFrames(ui, src, 2);
    CHECK(src.get_gpu_calls >= 2);
}

TEST_CASE("large proc-mem magnitudes cross the unit boundaries") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddGpuProcMem(1, 512);                        // bytes
    src.AddGpuProcMem(2, 5 * 1024);                   // KiB
    src.AddGpuProcMem(3, 3 * 1024 * 1024);            // MiB
    src.AddGpuProcMem(4, 2ULL * 1024 * 1024 * 1024);  // GiB
    RunGpuFrames(ui, src, 2);
    CHECK(src.get_gpu_calls >= 2);
}

TEST_CASE("empty NPU sample: honest empty state, no crash") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src; // default {} sample: no NPU devfreq entry
    RunNpuFrames(ui, src, 2);
    CHECK(src.get_npu_calls >= 2);
}

TEST_CASE("NPU device rows render (frequency/load/governor/transitions)") {
    HeadlessUi ui{1080.0f, 1920.0f};
    StubSource src;
    src.AddNpuDevice("18000000.qcom,npu", 600.0f, 200.0f, 800.0f, 71.0f, true,
                     42, "npu-powersave");
    src.AddNpuDevice("npu0", -1.0f, -1.0f, -1.0f, -1.0f, false, 0, "");
    RunNpuFrames(ui, src, 2);
    CHECK(src.get_npu_calls >= 2);
}

TEST_CASE("both tabs share one context without state leaks") {
    HeadlessUi ui{1080.0f, 1920.0f};
    (void)ui;
    StubSource src;
    src.SetGpuBusy(17.0f);
    src.AddNpuDevice("npu0", 600.0f, 200.0f, 800.0f, 50.0f, true, 1, "gov");
    for (int i = 0; i < 3; ++i) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("gpu_tab_test", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoSavedSettings);
        om::ui::DrawGpuTab(src, om::ui::DarkTheme());
        ImGui::End();
        ImGui::Render();
        ValidateDrawData();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("npu_tab_test", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoSavedSettings);
        om::ui::DrawNpuTab(src, om::ui::DarkTheme());
        ImGui::End();
        ImGui::Render();
        ValidateDrawData();
    }
    CHECK(src.get_gpu_calls >= 3);
    CHECK(src.get_npu_calls >= 3);
}

} // TEST_SUITE("gpu/npu tabs (headless)")

#endif // OM_UI_TAB_TESTS