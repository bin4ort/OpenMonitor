// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// PROC tab (SPEC §6/§7): on Android an unprivileged app can only enumerate
// its own UID's processes (kernel hidepid + SELinux — SPEC §7.4), so a
// process table would show only the monitor itself. The tab therefore
// degrades gracefully to a centered "PROC is not supported on your device"
// note. The issue #18 kill seam (CanKillProcess / KillProcess below) is kept
// dormant (and unit-tested) in case process visibility ever improves; it is
// deliberately NOT part of the frozen data contract.
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

class IDataSource;

void DrawProcTab(IDataSource& data, const ThemeColors& colors);

// Issue #18 (PROC kill) seam — currently dormant: the PROC tab renders a
// centered "not supported" note (no killable list), so this seam has no
// in-app caller; it is kept + tested in case process visibility improves.
// Kill scope would equal visibility scope: an unprivileged app can only
// signal same-UID processes (SPEC §7.4).
//
// True when `pid` may be signalled from the PROC tab: a positive pid that
// is not this app's own. The own pid is refused because signalling it would
// terminate the monitor itself (the app must not kill what it is looking
// at); pid <= 0 is refused because kill(0) signals the caller's whole
// process group and kill(-1) signals every accessible process — neither is
// a per-row action.
bool CanKillProcess(int pid);

// Deliver SIGTERM to `pid` (issue #18). Refuses the own pid and any
// pid <= 0 (see CanKillProcess); otherwise returns the kill(2) result.
// Fire-and-forget by design (v1): no confirmation dialog, no SIGKILL
// escalation — both flagged as future work. The killed row disappears on
// the next scan because the scanner re-enumerates /proc.
bool KillProcess(int pid);

} // namespace om::ui
