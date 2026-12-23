// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Issue #18 (PROC kill) seam tests. The PROC tab no longer renders a process
// table (Android per-UID visibility -> a centered "not supported" note), so
// the ACT-column rendering and footer-note cases that lived here are gone
// with it. What remains covers the kill seam itself, which is kept dormant
// (and tested) in case process visibility improves:
//
//  1. Kill-seam predicate (CanKillProcess / KillProcess): the own pid and
//     pid <= 0 are refused (kill(0) = whole process group, kill(-1) = every
//     accessible process — neither is a per-row action).
//  2. A real forked same-UID child is SIGTERM'd for real and reaped, and the
//     core scanner stops enumerating it afterwards.
//
// The seam lives in the UI layer (om_ui), so like its former siblings these
// cases compile only when the UI test target is active; otherwise this TU is
// a no-op.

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

#include "core/proc.hpp"
#include "ui/tabs/tab_proc.h"

namespace {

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

} // namespace

#endif // OM_UI_TAB_TESTS