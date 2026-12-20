// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Battery collector + derivation tests (core/battery.cpp, issue #16).
//
// The collector reads /sys/class/power_supply through the injectable-root
// convention (SPEC §4.4) against committed fixture trees:
//   real/sys/class/power_supply/**  — captured from the API 37 emulator's
//                                     Goldfish battery (charging @ 100%)
//   synth/sys/...                   — edge cases: level 0, negative current,
//                                     garbage health/temp, unclassifiable
//                                     supply, USB + Mains supplies
//   synth/sys2/...                  — supply not named "battery" ("batt0"),
//                                     "Not charging" space variant,
//                                     OverVoltage health
// plus derivation unit tests (power / time estimates) over every status and
// the unavailable-input matrix, and the missing-root degradation path.

#include <doctest/doctest.h>

#include <cstdint>
#include <optional>

#include "core/battery.h"
#include "test_util.hpp"

namespace {

// A plausible charging sample: 50% of a 3 Ah pack, 900 mA at 5 V.
om::BatterySample ChargingSample() {
    om::BatterySample s;
    s.level_percent = 50;
    s.status = om::BatteryStatus::kCharging;
    s.health = om::BatteryHealth::kGood;
    s.current_ua = 900000;        // 900 mA
    s.voltage_uv = 5000000;       // 5 V
    s.charge_full_uah = 3000000;  // 3 Ah
    return s;
}

} // namespace

TEST_SUITE("battery collector (sysfs fixtures)") {

TEST_CASE("real fixture: emulator charging state parses completely") {
    const om::ProcfsRoot root = testutil::real_root();
    const auto source = om::MakeSysfsBatterySource(root);
    REQUIRE(source != nullptr);
    CHECK(std::string(source->Name()) == "sysfs");

    const om::BatterySample s = source->Read();
    REQUIRE(s.level_percent.has_value());
    CHECK(*s.level_percent == 100);
    REQUIRE(s.status.has_value());
    CHECK(*s.status == om::BatteryStatus::kCharging);
    REQUIRE(s.health.has_value());
    CHECK(*s.health == om::BatteryHealth::kGood);
    REQUIRE(s.current_ua.has_value());
    CHECK(*s.current_ua == 900000);
    REQUIRE(s.voltage_uv.has_value());
    CHECK(*s.voltage_uv == 5000000);
    REQUIRE(s.temp_c.has_value());
    CHECK(*s.temp_c == doctest::Approx(25.0f)); // temp=250 (0.1 degC units)
    REQUIRE(s.charge_full_uah.has_value());
    CHECK(*s.charge_full_uah == 3000000);
    REQUIRE(s.charge_counter_uah.has_value());
    CHECK(*s.charge_counter_uah == 10000);
    REQUIRE(s.technology.has_value());
    CHECK(*s.technology == "Li-ion");
    REQUIRE(s.ac_online.has_value());
    CHECK(*s.ac_online == true);
    // The emulator exposes no USB supply: honestly unavailable.
    CHECK_FALSE(s.usb_online.has_value());
}

TEST_CASE("synth fixture: level 0, negative current, garbage nodes degrade") {
    om::ProcfsRoot root;
    root.sys = testutil::fixture("synth/sys");
    const auto source = om::MakeSysfsBatterySource(root);
    const om::BatterySample s = source->Read();

    REQUIRE(s.level_percent.has_value());
    CHECK(*s.level_percent == 0);
    REQUIRE(s.status.has_value());
    CHECK(*s.status == om::BatteryStatus::kDischarging);
    // health "Spicy Potato": unrecognized -> unavailable, never guessed.
    CHECK_FALSE(s.health.has_value());
    REQUIRE(s.current_ua.has_value());
    CHECK(*s.current_ua == -1500000); // signed AS REPORTED
    REQUIRE(s.voltage_uv.has_value());
    CHECK(*s.voltage_uv == 4200000);
    // temp "not-a-number": garbage -> unavailable.
    CHECK_FALSE(s.temp_c.has_value());
    REQUIRE(s.charge_full_uah.has_value());
    CHECK(*s.charge_full_uah == 4000000);
    // charge_counter / technology: nodes absent.
    CHECK_FALSE(s.charge_counter_uah.has_value());
    CHECK_FALSE(s.technology.has_value());
    REQUIRE(s.ac_online.has_value());
    CHECK(*s.ac_online == false);
    REQUIRE(s.usb_online.has_value());
    CHECK(*s.usb_online == true);
}

TEST_CASE("synth2 fixture: supply need not be named 'battery'; status/health variants") {
    om::ProcfsRoot root;
    root.sys = testutil::fixture("synth/sys2");
    const auto source = om::MakeSysfsBatterySource(root);
    const om::BatterySample s = source->Read();

    REQUIRE(s.level_percent.has_value());
    CHECK(*s.level_percent == 100);
    REQUIRE(s.status.has_value());
    CHECK(*s.status == om::BatteryStatus::kNotCharging); // "Not charging"
    REQUIRE(s.health.has_value());
    CHECK(*s.health == om::BatteryHealth::kOverVoltage);
    // No Mains/USB supplies in this tree.
    CHECK_FALSE(s.ac_online.has_value());
    CHECK_FALSE(s.usb_online.has_value());
}

TEST_CASE("missing power_supply root: everything unavailable, no crash") {
    om::ProcfsRoot root;
    root.sys = testutil::fixture("does_not_exist_at_all");
    const auto source = om::MakeSysfsBatterySource(root);
    const om::BatterySample s = source->Read(); // must not throw
    CHECK_FALSE(s.level_percent.has_value());
    CHECK_FALSE(s.status.has_value());
    CHECK_FALSE(s.health.has_value());
    CHECK_FALSE(s.current_ua.has_value());
    CHECK_FALSE(s.voltage_uv.has_value());
    CHECK_FALSE(s.temp_c.has_value());
    CHECK_FALSE(s.charge_full_uah.has_value());
    CHECK_FALSE(s.technology.has_value());
    CHECK_FALSE(s.ac_online.has_value());
    CHECK_FALSE(s.usb_online.has_value());
    // Derived values on an empty sample stay unavailable.
    CHECK_FALSE(om::BatteryPowerMw(s).has_value());
    CHECK_FALSE(om::BatteryTimeToFullH(s).has_value());
    CHECK_FALSE(om::BatteryTimeToEmptyH(s).has_value());
}

} // TEST_SUITE("battery collector (sysfs fixtures)")

TEST_SUITE("battery derivation") {

TEST_CASE("power: |I| * V in mW; unavailable inputs -> nullopt") {
    om::BatterySample s = ChargingSample();
    const std::optional<double> mw = om::BatteryPowerMw(s);
    REQUIRE(mw.has_value());
    CHECK(*mw == doctest::Approx(4500.0)); // 0.9 A * 5 V

    s.current_ua = -900000; // magnitude only
    REQUIRE(om::BatteryPowerMw(s).has_value());
    CHECK(*om::BatteryPowerMw(s) == doctest::Approx(4500.0));

    s.current_ua.reset();
    CHECK_FALSE(om::BatteryPowerMw(s).has_value());
    s.current_ua = 900000;
    s.voltage_uv.reset();
    CHECK_FALSE(om::BatteryPowerMw(s).has_value());
}

TEST_CASE("time to full: charging only, derivable inputs only") {
    om::BatterySample s = ChargingSample();
    // 50% of 3 Ah remaining -> 1.5 Ah to fill at 0.9 A = 1.666... h
    const std::optional<double> h = om::BatteryTimeToFullH(s);
    REQUIRE(h.has_value());
    CHECK(*h == doctest::Approx(1.0 / 0.6));

    s.status = om::BatteryStatus::kDischarging;
    CHECK_FALSE(om::BatteryTimeToFullH(s).has_value());
    s.status = om::BatteryStatus::kFull;
    CHECK_FALSE(om::BatteryTimeToFullH(s).has_value());
    s.status = om::BatteryStatus::kCharging;

    s.current_ua = 500; // below the 1 mA derivation floor
    CHECK_FALSE(om::BatteryTimeToFullH(s).has_value());
    s.current_ua = -900000; // direction from status, magnitude from |I|
    REQUIRE(om::BatteryTimeToFullH(s).has_value());

    s.level_percent = 100; // nothing left to charge
    CHECK_FALSE(om::BatteryTimeToFullH(s).has_value());
    s.level_percent = 50;
    s.charge_full_uah.reset();
    CHECK_FALSE(om::BatteryTimeToFullH(s).has_value());
    s.charge_full_uah = 3000000;
    s.level_percent.reset();
    CHECK_FALSE(om::BatteryTimeToFullH(s).has_value());
}

TEST_CASE("time to empty: discharging only, level > 0") {
    om::BatterySample s = ChargingSample();
    s.status = om::BatteryStatus::kDischarging;
    // 1.5 Ah remaining at 0.9 A = 1.666... h
    const std::optional<double> h = om::BatteryTimeToEmptyH(s);
    REQUIRE(h.has_value());
    CHECK(*h == doctest::Approx(1.0 / 0.6));

    s.status = om::BatteryStatus::kCharging;
    CHECK_FALSE(om::BatteryTimeToEmptyH(s).has_value());

    s.status = om::BatteryStatus::kDischarging;
    s.level_percent = 0; // already empty: no estimate
    CHECK_FALSE(om::BatteryTimeToEmptyH(s).has_value());
    s.level_percent = 50;
    s.current_ua = 0; // no measurable load
    CHECK_FALSE(om::BatteryTimeToEmptyH(s).has_value());
    s.current_ua = 900000;
    s.voltage_uv.reset(); // voltage irrelevant for the time estimate
    REQUIRE(om::BatteryTimeToEmptyH(s).has_value());
}

TEST_CASE("status/health display names: full enum coverage, unknown -> empty") {
    CHECK(std::string(om::BatteryStatusName(om::BatteryStatus::kNotCharging)) ==
          "Not charging");
    CHECK(std::string(om::BatteryStatusName(om::BatteryStatus::kDischarging)) ==
          "Discharging");
    CHECK(std::string(om::BatteryStatusName(om::BatteryStatus::kCharging)) ==
          "Charging");
    CHECK(std::string(om::BatteryStatusName(om::BatteryStatus::kFull)) == "Full");
    CHECK(std::string(om::BatteryStatusName(om::BatteryStatus::kUnknown)) == "");

    CHECK(std::string(om::BatteryHealthName(om::BatteryHealth::kGood)) == "Good");
    CHECK(std::string(om::BatteryHealthName(om::BatteryHealth::kOverheat)) ==
          "Overheat");
    CHECK(std::string(om::BatteryHealthName(om::BatteryHealth::kCold)) == "Cold");
    CHECK(std::string(om::BatteryHealthName(om::BatteryHealth::kDead)) == "Dead");
    CHECK(std::string(om::BatteryHealthName(om::BatteryHealth::kOverVoltage)) ==
          "Over voltage");
    CHECK(std::string(om::BatteryHealthName(om::BatteryHealth::kFailure)) ==
          "Failure");
    CHECK(std::string(om::BatteryHealthName(om::BatteryHealth::kUnknown)) == "");
}

} // TEST_SUITE("battery derivation")