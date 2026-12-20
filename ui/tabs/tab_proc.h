// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// PROC tab (SPEC §6): headline visible-process count + a sortable process
// list (NAME / STATE / CPU% / RSS, plus THREADS / UID when the source
// provides them, plus an ACT kill column — issue #18) + an honest
// visibility/kill-scope footer (SPEC §7.4). Consumes IDataSource for data;
// the kill action itself is a UI-layer seam (CanKillProcess / KillProcess
// below) — deliberately NOT part of the frozen data contract.
#pragma once

#include "imgui.h"

#include "ui/theme.h"

namespace om::ui {

class IDataSource;

void DrawProcTab(IDataSource& data, const ThemeColors& colors);

// Issue #18 (PROC kill): the ACT column renders a plain "kill" button per
// row; tapping it delivers SIGTERM. Kill scope equals visibility scope: an
// unprivileged app can only signal same-UID processes, and under hidepid=2
// that is exactly the set the scanner sees (SPEC §7.4).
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
