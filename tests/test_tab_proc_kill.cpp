// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Issue #18 (PROC kill) tests: the ACT column's kill action. Three layers:
//
//  1. Kill-seam predicate (CanKillProcess / KillProcess): the own pid and
//     pid <= 0 are refused (kill(0) = whole process group, kill(-1) = every
//     accessible process — neither is a per-row action); a real forked
//     same-UID child is SIGTERM'd for real and reaped, and the core scanner
//     stops enumerating it afterwards (the PROC row disappears).
//  2. ACT column rendering: draw-data vertex counting. The themed button
//     colour (ImGuiCol_Button) appears exactly on killable rows and never
//     on the app's own pid (house dash). Nothing else in a PROC-tab frame
//     draws with ImGuiCol_Button: row stripes use TableRowBg, the child
//     background ChildBg, the header band TableHeaderBg, the scrollbar
//     ScrollbarGrab — so button-coloured vertices identify kill buttons.
//  3. Footer honesty notes (SPEC §7.4 visibility note + the issue #18
//     kill-scope line): captured through ImGui logging (LogToFile) and
//     asserted as substrings — draw data carries geometry, not string
//     content.
//
// Fixtures mirror tests/test_tab_proc.cpp (each TU owns its own copies —
// anonymous namespaces cannot be shared). Like that file, these cases
// compile only when the UI layer is visible (imgui.h + implot.h
// resolvable); otherwise this TU is a no-op.

#include <doctest/doctest.h>

#if defined(__has_include)
#if __has_include("imgui.h") && __has_include("implot.h")
#define OM_UI_TAB_TESTS 1
#endif
#endif

#ifdef OM_UI_TAB_TESTS

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "imgui.h"
#include "implot.h"

#include "core/proc.hpp"
#include "ui/data_source.h"
#include "ui/tabs/tab_proc.h"
#include "ui/theme.h"

namespace {

// ---------------------------------------------------------------------------
// Stub data source: implements the FULL frozen IDataSource contract with
// fixed, test-controlled data. Interned strings live in a deque so every
// string_view stays valid no matter how many later interns happen.
// (Duplicated from test_tab_proc.cpp — anonymous namespaces are per-TU.)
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
// OmUiInit minus the window system. (Duplicated from test_tab_proc.cpp.)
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

// ---------------------------------------------------------------------------
// Frame helpers.
// ---------------------------------------------------------------------------

// One full frame: NewFrame -> window -> DrawProcTab -> Render. (Same window
// flags as test_tab_proc.cpp's RenderProcFrame.)
void RenderProcFrame(StubSource& src) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("proc_tab_kill_test", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    om::ui::DrawProcTab(src, om::ui::DarkTheme());
    ImGui::End();
    ImGui::Render();
}

// Sum the draw vertices whose colour is exactly `col`. The PROC tab's only
// ImGuiCol_Button consumer is the ACT column's kill button (row stripes use
// TableRowBg, the child background ChildBg, the header band TableHeaderBg),
// so this counts kill-button backgrounds — one themed chip per button.
int CountColoredVerts(const ImDrawData& dd, ImU32 col) {
    int count = 0;
    for (int i = 0; i < dd.CmdListsCount; ++i) {
        const ImDrawList* list = dd.CmdLists[i];
        for (int v = 0; v < list->VtxBuffer.Size; ++v) {
            if (list->VtxBuffer[v].col == col) ++count;
        }
    }
    return count;
}

// Render one PROC frame and return how many draw vertices carry the themed
// button colour (ImGuiCol_Button) — i.e. how many kill buttons were drawn.
// The colour is read after the theme is applied (HeadlessUi ctor).
int RenderProcFrameCountButtons(StubSource& src) {
    RenderProcFrame(src);
    const ImDrawData* dd = ImGui::GetDrawData();
    REQUIRE(dd != nullptr);
    const ImU32 button_col = ImGui::ColorConvertFloat4ToU32(
        ImGui::GetStyle().Colors[ImGuiCol_Button]);
    return CountColoredVerts(*dd, button_col);
}

// One PROC frame with ImGui logging on, capturing every rendered text run
// to `log_path` (LogToFile opens in append mode — the caller removes any
// stale file first). LogRenderedText receives the FULL string, not the
// wrapped fragments, so substring assertions work across wraps. LogFinish
// runs via the scope guard (a no-op when logging is not active).
void RenderLoggingProcFrame(StubSource& src, const std::filesystem::path& log_path) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("proc_tab_kill_log_test", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    ImGui::LogToFile(-1, log_path.c_str());
    struct LogFinishGuard {
        ~LogFinishGuard() { ImGui::LogFinish(); }
    } guard;
    om::ui::DrawProcTab(src, om::ui::DarkTheme());
    ImGui::End();
    ImGui::Render();
}

// ---------------------------------------------------------------------------
// 1. Kill-seam predicate.
// ---------------------------------------------------------------------------

TEST_CASE("kill seam refuses the own pid and non-positive pids") {
    // The own pid would terminate the monitor itself — never killable.
    CHECK_FALSE(om::ui::CanKillProcess(::getpid()));
    // kill(0) signals the caller's whole process group; kill(-1) signals
    // every accessible process. Neither is a per-row action.
    CHECK_FALSE(om::ui::CanKillProcess(0));
    CHECK_FALSE(om::ui::CanKillProcess(-1));
    // A syntactically valid foreign pid passes the predicate (existence is
    // irrelevant to the guard — kill(2) decides that at signal time).
    CHECK(om::ui::CanKillProcess(12345));

    // KillProcess refuses the same set and never signals: the app stays
    // alive (kill(getpid(), 0) == 0 proves the process still exists).
    CHECK_FALSE(om::ui::KillProcess(::getpid()));
    CHECK_FALSE(om::ui::KillProcess(0));
    CHECK_FALSE(om::ui::KillProcess(-7));
    CHECK(::kill(::getpid(), 0) == 0);
}

// ---------------------------------------------------------------------------
// 2. Real kill against a real same-UID child (the exact scope the PROC tab
//    can act on: an unprivileged app can only signal same-UID processes).
// ---------------------------------------------------------------------------

TEST_CASE("kill seam SIGTERM'd a real forked child and the scanner drops it") {
    pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        // The child inherits the test process's signal dispositions,
        // including doctest's POSIX crash handlers: left in place they
        // would fire on the SIGTERM below and print a bogus "test case
        // CRASHED" summary into the shared stderr. Restore the default
        // disposition and silence the child's output descriptors, then
        // block forever. No handler is installed for SIGTERM, so the
        // default disposition terminates it. Pure fork (no exec) keeps
        // the test hermetic — no PATH dependency — while still exercising
        // kill(2) against a live, same-UID process with a /proc entry.
        ::signal(SIGTERM, SIG_DFL);
        ::close(STDOUT_FILENO);
        ::close(STDERR_FILENO);
        for (;;) ::pause();
    }

    // Scope guard: never leave a zombie or a live child behind, whichever
    // path the test takes. `reaped` tracks whether waitpid already collected
    // the child (signalling a reaped pid could hit a reused one).
    bool reaped = false;
    struct ChildGuard {
        pid_t pid;
        bool& reaped;
        ~ChildGuard() {
            if (!reaped) {
                ::kill(pid, SIGKILL);
                int status = 0;
                while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
                }
            }
        }
    } guard{child, reaped};

    // The child must be visible to the scanner (same UID, hidepid=2 scope)
    // before it can be killed — that is the PROC tab's premise (SPEC §7.4).
    om::ProcessScanner scanner;
    bool seen = false;
    for (int i = 0; i < 200 && !seen; ++i) {
        for (const om::ProcessRow& row : scanner.scan(0.0)) {
            if (static_cast<pid_t>(row.pid) == child) {
                seen = true;
                break;
            }
        }
        if (!seen) ::usleep(10000);
    }
    REQUIRE(seen);

    // The real kill: SIGTERM through the production seam.
    REQUIRE(om::ui::KillProcess(static_cast<int>(child)) == true);

    // The child terminates via SIGTERM and is reaped (no zombie).
    bool gone = false;
    int child_status = 0;
    for (int i = 0; i < 300 && !gone; ++i) {
        int status = 0;
        const pid_t w = ::waitpid(child, &status, WNOHANG);
        if (w == child) {
            reaped = true;
            child_status = status;
            gone = true;
        } else if (w < 0 && errno != EINTR) {
            break; // waitpid failed for a real reason — let REQUIREs report
        } else {
            ::usleep(10000);
        }
    }
    REQUIRE(gone);
    CHECK(WIFSIGNALED(child_status));
    CHECK(WTERMSIG(child_status) == SIGTERM);
    // The pid is gone for good (ESRCH), not merely reaped-into-reuse.
    // Capture errno immediately: anything running between the failing
    // call and the check (including the test framework itself) may
    // clobber it.
    const int kill_rc = ::kill(child, 0);
    const int kill_errno = errno;
    CHECK(kill_rc == -1);
    CHECK(kill_errno == ESRCH);

    // And the scanner no longer enumerates it — the PROC row disappears on
    // the next scan (the v1 "row disappears next scan" behaviour).
    bool still_listed = false;
    for (int attempt = 0; attempt < 50 && !still_listed; ++attempt) {
        for (const om::ProcessRow& row : scanner.scan(0.0)) {
            if (static_cast<pid_t>(row.pid) == child) {
                still_listed = true;
                break;
            }
        }
        if (!still_listed) break; // gone on the first clean scan
        ::usleep(10000);          // still there — give the reap a moment
    }
    CHECK_FALSE(still_listed);
}

// ---------------------------------------------------------------------------
// 3. ACT column rendering: one kill button per killable row, house dash for
//    the app's own pid.
// ---------------------------------------------------------------------------

TEST_CASE("ACT column renders a kill button per killable row, dash for own pid") {
    HeadlessUi ui{1080.0f, 1920.0f};
    const int own = ::getpid();

    // Three rows, `killable` of them killable (fixed foreign pids — never
    // equal to the test process's own pid, which would flip the expectation).
    // The rest carry the own pid and must render the house dash, not a
    // button.
    auto count_buttons = [&](int killable) {
        StubSource src;
        for (int i = 0; i < 3; ++i) {
            const int pid = (i < killable) ? (900001 + i) : own;
            src.AddProc(pid, "proc" + std::to_string(pid), "S", 1.0f * i, 10.0f, 1,
                        10000);
        }
        return RenderProcFrameCountButtons(src);
    };

    const int none = count_buttons(0);
    const int one = count_buttons(1);
    const int two = count_buttons(2);

    // Own pid never renders a button (house dash convention).
    CHECK(none == 0);
    // One killable row renders a button (themed chip = >= 1 coloured verts).
    CHECK(one > 0);
    // One button per killable row.
    CHECK(two > one);
}

// ---------------------------------------------------------------------------
// 4. Footer honesty notes (SPEC §7.4 + issue #18 kill scope).
// ---------------------------------------------------------------------------

TEST_CASE("footer carries the visibility note and the kill-scope note") {
    HeadlessUi ui{1080.0f, 1920.0f};

    // Unique, TMPDIR-respecting log path (fs::temp_directory_path honours
    // TMPDIR); LogToFile appends, so remove any stale file first.
    const std::filesystem::path log_path =
        std::filesystem::temp_directory_path() /
        ("om_proc_kill_footer_" + std::to_string(::getpid()) + ".log");
    std::filesystem::remove(log_path);

    StubSource src;
    src.AddProc(::getpid(), "self", "S", 0.0f, 1.0f, 1, 10000);
    src.AddProc(900001, "alpha", "S", 1.0f, 2.0f, 2, 10000);
    RenderLoggingProcFrame(src, log_path);

    std::string content;
    {
        std::ifstream in(log_path);
        REQUIRE(in.is_open());
        content.assign(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
    }
    std::filesystem::remove(log_path);

    // SPEC §7.4 visibility note (regression: still rendered, unchanged).
    CHECK(content.find("Only the processes this app may inspect are listed") !=
          std::string::npos);
    // Issue #18 kill-scope note: kill scope equals visibility scope.
    CHECK(content.find("Kill affects only processes this app owns") !=
          std::string::npos);
    CHECK(content.find("neither visible nor killable") != std::string::npos);
}

} // namespace

#endif // OM_UI_TAB_TESTS
