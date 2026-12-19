// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Shared test helpers: fixture paths.

#pragma once

#include <string>

#include "core/om_core.hpp"

#ifndef OM_TEST_FIXTURES_DIR
#error "OM_TEST_FIXTURES_DIR must be defined by the build (see tests/CMakeLists.txt)"
#endif

namespace testutil {

// Absolute path of the fixtures root (baked in at configure time).
inline std::string fixtures_root() { return OM_TEST_FIXTURES_DIR; }

// Path of a fixture file relative to the fixtures root.
inline std::string fixture(std::string_view rel) {
  return fixtures_root() + "/" + std::string(rel);
}

// ProcfsRoot pointing at the real captured fixtures:
//   real/stat, real/meminfo, ... + real/sys/** for sysfs nodes.
inline om::ProcfsRoot real_root() {
  return om::ProcfsRoot(fixture("real"), fixture("real/sys"));
}

// ProcfsRoot pointing at the synthetic edge-case fixtures:
//   synth/proc/** + synth/sys/**.
inline om::ProcfsRoot synth_root() {
  return om::ProcfsRoot(fixture("synth/proc"), fixture("synth/sys"));
}

// Read a fixture file into a string; fails the test loudly if missing
// (fixtures are committed data — a missing fixture is a build/repo problem,
// not a runtime degradation case).
std::string require_fixture(std::string_view rel);

}  // namespace testutil