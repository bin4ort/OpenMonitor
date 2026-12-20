// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Battery collector: /sys/class/power_supply reader + the BatterySource
// abstraction the BATT tab consumes (issue #16).
//
// Placement rationale: the collector is pure POSIX C++ with an injectable
// root (SPEC §4.4), so it lives in core/ next to the other collectors and
// is fixture-testable in the host suite — app/ is not compiled by the host
// test build. The Android-side wiring (probe + fallback selection +
// registration with the UI layer) lives in app/battery_source.{h,cpp}.
//
// Data-source rules (SPEC §7): every field is optional; a missing or
// unreadable node means "unavailable" (std::nullopt) and never throws,
// crashes, or fabricates a value. Derived values (power, time estimates)
// are pure functions of the sample and return nullopt when not derivable.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "om_core.hpp" // ProcfsRoot (injectable-root convention)

namespace om {

// ---------------------------------------------------------------------------
// Battery state enums. kUnknown is the "node missing or unrecognized"
// marker — never a fabricated state.
// ---------------------------------------------------------------------------

// power_supply `status` values (kernel names; parsing is case/space
// tolerant: "Not charging", "not-charging" etc. all map to kNotCharging).
enum class BatteryStatus {
  kUnknown = -1,
  kNotCharging = 0,
  kDischarging,
  kCharging,
  kFull,
};

// power_supply `health` values (kernel names).
enum class BatteryHealth {
  kUnknown = -1,
  kGood = 0,
  kOverheat,
  kCold,
  kDead,
  kOverVoltage,
  kFailure,
};

// Human-readable names for the UI ("" for kUnknown — the UI renders "-").
const char* BatteryStatusName(BatteryStatus status);
const char* BatteryHealthName(BatteryHealth health);

// ---------------------------------------------------------------------------
// One battery snapshot. All fields optional (SPEC §7); the collector fills
// in what the platform exposes and leaves the rest nullopt.
// ---------------------------------------------------------------------------
struct BatterySample {
  std::optional<int> level_percent;    // `capacity`, 0..100
  std::optional<BatteryStatus> status; // `status`
  std::optional<BatteryHealth> health; // `health`
  std::optional<std::int64_t> current_ua; // `current_now`, µA, signed AS
                                          // REPORTED by the kernel (sign
                                          // conventions vary by vendor —
                                          // direction comes from `status`)
  std::optional<std::int64_t> voltage_uv; // `voltage_now`, µV
  std::optional<float> temp_c;            // `temp` (0.1 °C units) -> °C
  std::optional<std::int64_t> charge_full_uah; // `charge_full`, µAh
  std::optional<std::int64_t> charge_counter_uah; // `charge_counter`, µAh.
      // Collected for future use but deliberately NOT used for the v1 time
      // estimates: some sources (verified on the API 37 emulator) report a
      // counter that does not track `capacity`, which would fabricate a
      // wrong estimate. The estimates below derive remaining charge from
      // level_percent * charge_full_uah instead.
  std::optional<std::string> technology; // `technology` (e.g. "Li-ion")
  std::optional<bool> ac_online;         // Mains supply `online` (0/1)
  std::optional<bool> usb_online;        // USB supply `online` (0/1)
};

// ---------------------------------------------------------------------------
// BatterySource: the pull-based interface the BATT tab renders. Deliberately
// DECOUPLED from IDataSource (ui/data_source.h): battery data does not flow
// through the sampler in v1 (issue #16) — the tab reads this once per frame.
// Implementations: the sysfs collector below (POSIX) and, if the pure-native
// path ever proves insufficient, a JNI BatteryManager helper (app/).
// ---------------------------------------------------------------------------
class BatterySource {
public:
  virtual ~BatterySource() = default;

  // Current snapshot. Must never throw; unavailable metrics stay nullopt.
  // Const: pulling a snapshot does not mutate logical state.
  [[nodiscard]] virtual BatterySample Read() const = 0;

  // Short implementation name for diagnostics (e.g. "sysfs", "jni").
  [[nodiscard]] virtual const char* Name() const = 0;
};

// The pure-POSIX /sys/class/power_supply collector. `root` is injectable per
// SPEC §4.4 (tests point it at fixture trees); default reads /sys.
//
// Discovery: enumerate <root>/class/power_supply/*, classify each entry by
// its `type` node (Battery / Mains / USB), read the battery supply's nodes
// plus the Mains/USB `online` state. A missing directory or node simply
// leaves the corresponding field nullopt.
[[nodiscard]] std::unique_ptr<BatterySource> MakeSysfsBatterySource(
    ProcfsRoot root = {});

// ---------------------------------------------------------------------------
// Derived values (pure; nullopt when not derivable — SPEC §7: never
// fabricate). Conventions:
//   - Direction comes from `status` (authoritative); `current_ua` magnitude
//     from |current| (the emulator and some vendors report a positive
//     magnitude regardless of direction).
//   - Remaining charge = level_percent/100 * charge_full_uah (see the
//     charge_counter note in BatterySample).
//   - A current below kMinDeriveCurrentUa (1 mA) is treated as unavailable
//     for time estimates (division blow-up / trickle-charge noise).
// ---------------------------------------------------------------------------
inline constexpr std::int64_t kMinDeriveCurrentUa = 1000;

// Instantaneous electrical power |I| * V in mW; nullopt when current or
// voltage is unavailable.
[[nodiscard]] std::optional<double> BatteryPowerMw(const BatterySample& s);

// Hours until fully charged (status == kCharging only), else nullopt.
[[nodiscard]] std::optional<double> BatteryTimeToFullH(const BatterySample& s);

// Hours until empty (status == kDischarging only), else nullopt.
[[nodiscard]] std::optional<double> BatteryTimeToEmptyH(const BatterySample& s);

} // namespace om