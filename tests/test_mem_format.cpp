// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Host tests for the byte-formatting utility (ui/mem_format.{h,cpp}), added
// with the MEM rework / GB-GiB settings toggle. Covers:
//  - GiB (2^30) and GB (10^9) conversion correctness from MiB-based values,
//  - the sub-unit MiB tier (values below one unit stay readable in MiB),
//  - SPEC §7 sentinel handling (negative / non-finite -> "-", never crash),
//  - GiB as the DEFAULT unit (kDefaultUnit and the initial ActiveUnit()),
//  - percentage formatting: rounded (headline and detail rows must agree)
//    and sentinel-safe.
//
// No ImGui needed -- the utility is display-layer pure logic.

#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <string>

#include "ui/mem_format.h"

namespace {

// The active-unit global is process-wide (UI-thread bridge); every test that
// touches it restores the default on exit so test order never leaks state.
struct UnitScope {
    UnitScope() { om::ui::memfmt::SetActiveUnit(om::ui::memfmt::kDefaultUnit); }
    ~UnitScope() { om::ui::memfmt::SetActiveUnit(om::ui::memfmt::kDefaultUnit); }
};

} // namespace

TEST_SUITE("mem_format") {

TEST_CASE("default unit is GiB") {
    UnitScope scope;
    CHECK(om::ui::memfmt::kDefaultUnit == om::ui::memfmt::Unit::Gib);
    CHECK(om::ui::memfmt::ActiveUnit() == om::ui::memfmt::Unit::Gib);
    CHECK(std::string(om::ui::memfmt::UnitLabel(om::ui::memfmt::kDefaultUnit)) == "GiB");
}

TEST_CASE("GiB conversion (2^30 bytes)") {
    using om::ui::memfmt::FormatMib;
    using om::ui::memfmt::Unit;
    CHECK(FormatMib(1024.0f, Unit::Gib) == "1.00 GiB");
    CHECK(FormatMib(4800.0f, Unit::Gib) == "4.69 GiB");   // 4.6875 rounds to 4.69
    CHECK(FormatMib(7734.0f, Unit::Gib) == "7.55 GiB");   // 7.5527...
    CHECK(FormatMib(2048.0f, Unit::Gib) == "2.00 GiB");
    CHECK(FormatMib(1023.9f, Unit::Gib) == "1024 MiB");   // below threshold, %.0f tier
    CHECK(FormatMib(700.0f, Unit::Gib) == "700 MiB");
    CHECK(FormatMib(0.0f, Unit::Gib) == "0 MiB");         // zero is a valid reading
}

TEST_CASE("GB conversion (10^9 bytes)") {
    using om::ui::memfmt::FormatMib;
    using om::ui::memfmt::Unit;
    // 1 MiB = 1.048576 MB; 1024 MiB = 1 GiB = 1.073741824 GB.
    CHECK(FormatMib(1024.0f, Unit::Gb) == "1.07 GB");
    CHECK(FormatMib(1000.0f, Unit::Gb) == "1.05 GB");     // 1.048576 rounds to 1.05
    CHECK(FormatMib(4800.0f, Unit::Gb) == "5.03 GB");     // 5.0331648
    CHECK(FormatMib(7734.0f, Unit::Gb) == "8.11 GB");     // 8.10968...
    // Threshold: 1 GB = 953.67431640625 MiB; below it the MiB tier holds.
    CHECK(FormatMib(953.0f, Unit::Gb) == "953 MiB");
    CHECK(FormatMib(700.0f, Unit::Gb) == "700 MiB");      // sub-unit stays MiB in both units
}

TEST_CASE("sentinel handling (SPEC §7)") {
    using om::ui::memfmt::FormatMib;
    using om::ui::memfmt::FormatPercent;
    using om::ui::memfmt::Unit;
    const float nan_v = std::numeric_limits<float>::quiet_NaN();
    const float inf_v = std::numeric_limits<float>::infinity();
    for (const Unit u : {Unit::Gib, Unit::Gb}) {
        CAPTURE(static_cast<int>(u));
        CHECK(FormatMib(-1.0f, u) == "-");     // CoreDataSource unavailability sentinel
        CHECK(FormatMib(-0.5f, u) == "-");
        CHECK(FormatMib(nan_v, u) == "-");
        CHECK(FormatMib(inf_v, u) == "-");
    }
    CHECK(FormatPercent(-1.0f) == "-");
    CHECK(FormatPercent(nan_v) == "-");
    CHECK(FormatPercent(inf_v) == "-");
}

TEST_CASE("percent formatting rounds, never truncates") {
    using om::ui::memfmt::FormatPercent;
    // Issue #10 complaint class: headline 32% vs used-row 31% (truncation).
    // Rounding keeps a headline and its detail row consistent.
    CHECK(FormatPercent(61.7f) == "62%");
    CHECK(FormatPercent(31.5f) == "32%"); // .5 rounds up here (glibc nearest)
    CHECK(FormatPercent(0.0f) == "0%");
    CHECK(FormatPercent(100.0f) == "100%");
    CHECK(FormatPercent(37.4f) == "37%");
}

TEST_CASE("active-unit bridge tracks Set/Active") {
    UnitScope scope;
    CHECK(om::ui::memfmt::ActiveUnit() == om::ui::memfmt::Unit::Gib);
    om::ui::memfmt::SetActiveUnit(om::ui::memfmt::Unit::Gb);
    CHECK(om::ui::memfmt::ActiveUnit() == om::ui::memfmt::Unit::Gb);
    CHECK(std::string(om::ui::memfmt::UnitLabel(om::ui::memfmt::ActiveUnit())) == "GB");
    om::ui::memfmt::SetActiveUnit(om::ui::memfmt::Unit::Gib);
    CHECK(om::ui::memfmt::ActiveUnit() == om::ui::memfmt::Unit::Gib);
}

} // TEST_SUITE