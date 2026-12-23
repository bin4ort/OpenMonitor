// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_proc.h"

#include <algorithm>
#include <signal.h>
#include <unistd.h>

#include "ui/data_source.h"

namespace om::ui {

// ---------------------------------------------------------------------------
// Issue #18 kill seam. Public (not in the anonymous namespace) so the tests
// drive it directly. NOTE: the PROC tab no longer renders a process table —
// under Android's per-UID /proc visibility an unprivileged app can only ever
// enumerate its own UID (the monitor itself), so the tab degrades to a
// centered "not supported" note (SPEC §7). The seam is kept dormant (and
// covered by tests/test_tab_proc_kill.cpp) in case process visibility ever
// improves; it is deliberately NOT part of the frozen data contract.
// ---------------------------------------------------------------------------

bool CanKillProcess(int pid) {
    // The own pid is never killable: signalling it would terminate the
    // monitor itself (the app must not kill what it is looking at). pid <= 0
    // is refused too: kill(0) signals the caller's whole process group and
    // kill(-1) signals every accessible process — neither is a per-row action.
    return pid > 0 && pid != ::getpid();
}

bool KillProcess(int pid) {
    if (!CanKillProcess(pid)) {
        return false;
    }
    // SIGTERM: the default, catchable termination signal — the same scope a
    // same-UID user would use from a shell. Fire-and-forget by design (v1,
    // flagged as future work): no confirmation dialog, no SIGKILL escalation.
    return ::kill(pid, SIGTERM) == 0;
}

namespace {

// Centered dim text for the tab's graceful-degradation state: positions the
// text in the middle of the available content region (both axes) via
// SetCursorPos — a direct, well-defined placement that avoids the left-align
// pitfall of zero-height Dummy + SameLine (see tab_hist.cpp). SPEC §7.
void DrawCenteredDimText(const char* text, const ThemeColors& colors) {
    const ImVec2 text_size = ImGui::CalcTextSize(text);
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         std::max(0.0f, (avail.x - text_size.x) * 0.5f));
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() +
                         std::max(0.0f, (avail.y - text_size.y) * 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

} // namespace

// PROC tab (SPEC §6/§7): degrades to a centered "not supported" note. On
// Android an unprivileged app can only enumerate its own UID's processes
// (kernel hidepid + SELinux — SPEC §7.4), so a process table would show only
// the monitor itself; per the UI policy the tab shows an honest centered note
// instead of a misleading own-app-only list. No process data is consumed.
void DrawProcTab(IDataSource& data, const ThemeColors& colors) {
    (void)data; // the feature is unsupported — nothing to render from data
    DrawCenteredDimText("PROC is not supported on your device", colors);
}

} // namespace om::ui