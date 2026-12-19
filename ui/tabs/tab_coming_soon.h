// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// "Coming in a later milestone" panels for tabs whose data sources are not
// wired yet (NET/PROC in the foundation phase). Deliberately unimpressive:
// no fake data (SPEC §7.4 honesty).
#pragma once

#include "imgui.h"

#include <span>
#include <string_view>

namespace om::ui {

void DrawComingSoonPanel(const char* metric, ImVec4 accent,
                         std::span<const std::string_view> planned);

} // namespace om::ui