// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "battery.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <dirent.h>

#include <algorithm>
#include <cerrno>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "internal.hpp"

namespace om {

namespace {

// Lowercase ASCII copy of a trimmed view (status/health/type matching is
// case-insensitive across kernel versions and vendors).
std::string lower_trimmed(std::string_view s) {
  std::string out(internal::trim(s));
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

// Collapse a status/health token to its comparison key: lowercase, with
// spaces, hyphens and underscores dropped ("Not charging" / "not-charging"
// / "NOT_CHARGING" all -> "notcharging").
std::string collapse(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == ' ' || c == '-' || c == '_') continue;
    out.push_back(static_cast<char>(
        (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c));
  }
  return out;
}

std::optional<BatteryStatus> parse_status(std::string_view raw) {
  const std::string key = collapse(raw);
  if (key == "charging") return BatteryStatus::kCharging;
  if (key == "discharging") return BatteryStatus::kDischarging;
  if (key == "full") return BatteryStatus::kFull;
  if (key == "notcharging") return BatteryStatus::kNotCharging;
  return std::nullopt; // unknown/unrecognized -> unavailable (SPEC §7)
}

std::optional<BatteryHealth> parse_health(std::string_view raw) {
  const std::string key = collapse(raw);
  if (key == "good") return BatteryHealth::kGood;
  if (key == "overheat") return BatteryHealth::kOverheat;
  if (key == "cold") return BatteryHealth::kCold;
  if (key == "dead") return BatteryHealth::kDead;
  if (key == "overvoltage") return BatteryHealth::kOverVoltage;
  if (key == "failure") return BatteryHealth::kFailure;
  return std::nullopt;
}

// Read one sysfs node and parse it as a signed integer. nullopt when the
// node is missing/unreadable or its content is not a strict integer.
std::optional<std::int64_t> read_int_node(const std::string& dir,
                                          std::string_view name) {
  const auto text = internal::read_file(dir + "/" + std::string(name));
  if (!text) return std::nullopt;
  return internal::parse_i64(*text);
}

// Read one sysfs node as trimmed text; nullopt when missing or empty.
std::optional<std::string> read_text_node(const std::string& dir,
                                          std::string_view name) {
  const auto text = internal::read_file(dir + "/" + std::string(name));
  if (!text) return std::nullopt;
  const std::string_view trimmed = internal::trim(*text);
  if (trimmed.empty()) return std::nullopt;
  return std::string(trimmed);
}

// List the immediate children of `path` (names only). Unlike
// internal::list_dir this captures errno so callers can tell "denied"
// (EACCES — e.g. an SELinux policy refusal) from "absent" (ENOENT); the
// app-layer battery probe logs this distinction.
std::vector<std::string> list_children(const std::string& path, int* errno_out) {
  *errno_out = 0;
  std::vector<std::string> names;
  DIR* dir = ::opendir(path.c_str());
  if (dir == nullptr) {
    *errno_out = errno;
    return names;
  }
  while (const dirent* ent = ::readdir(dir)) {
    std::string_view name{ent->d_name};
    if (name == "." || name == "..") continue;
    names.emplace_back(name);
  }
  ::closedir(dir);
  std::sort(names.begin(), names.end()); // deterministic discovery order
  return names;
}

// Pure reader: the whole /sys/class/power_supply walk in one pass. Kept
// separate from the BatterySource class so tests can drive it directly.
BatterySample read_sysfs_sample(const ProcfsRoot& root, int* supply_dir_errno) {
  BatterySample sample;
  *supply_dir_errno = 0;
  const std::string ps_dir = root.sys_path("class/power_supply");
  const std::vector<std::string> supplies = list_children(ps_dir, supply_dir_errno);
  if (supplies.empty()) return sample; // missing or unreadable: nothing to do

  // Classify every supply by its `type` node. First entry of each kind wins
  // (deterministic order); a supply literally named "battery"/"ac"/"usb"
  // wins over an earlier type-match of the same kind.
  std::string battery_dir;
  std::string mains_dir;
  std::string usb_dir;
  for (const std::string& name : supplies) {
    const std::string dir = ps_dir + "/" + name;
    const std::optional<std::string> type = read_text_node(dir, "type");
    if (!type) continue;
    const std::string kind = lower_trimmed(*type);
    if (kind == "battery") {
      if (battery_dir.empty() || name == "battery") battery_dir = dir;
    } else if (kind == "mains") {
      if (mains_dir.empty() || name == "ac") mains_dir = dir;
    } else if (kind == "usb") {
      if (usb_dir.empty() || name == "usb") usb_dir = dir;
    }
  }

  if (!battery_dir.empty()) {
    if (const std::optional<std::int64_t> capacity =
            read_int_node(battery_dir, "capacity")) {
      sample.level_percent = static_cast<int>(*capacity);
    }
    if (const std::optional<std::string> status =
            read_text_node(battery_dir, "status")) {
      sample.status = parse_status(*status);
    }
    if (const std::optional<std::string> health =
            read_text_node(battery_dir, "health")) {
      sample.health = parse_health(*health);
    }
    sample.current_ua = read_int_node(battery_dir, "current_now");
    sample.voltage_uv = read_int_node(battery_dir, "voltage_now");
    if (const std::optional<std::int64_t> temp =
            read_int_node(battery_dir, "temp")) {
      sample.temp_c = static_cast<float>(*temp) / 10.0f; // 0.1 degC units
    }
    sample.charge_full_uah = read_int_node(battery_dir, "charge_full");
    sample.charge_counter_uah = read_int_node(battery_dir, "charge_counter");
    sample.technology = read_text_node(battery_dir, "technology");
  }
  if (!mains_dir.empty()) {
    if (const std::optional<std::int64_t> online =
            read_int_node(mains_dir, "online")) {
      sample.ac_online = (*online != 0);
    }
  }
  if (!usb_dir.empty()) {
    if (const std::optional<std::int64_t> online =
            read_int_node(usb_dir, "online")) {
      sample.usb_online = (*online != 0);
    }
  }
  return sample;
}

class SysfsBatterySource final : public BatterySource {
public:
  explicit SysfsBatterySource(ProcfsRoot root) : root_(std::move(root)) {}

  BatterySample Read() const override {
    int err = 0;
    return read_sysfs_sample(root_, &err);
  }

  const char* Name() const override { return "sysfs"; }

private:
  ProcfsRoot root_;
};

} // namespace

const char* BatteryStatusName(BatteryStatus status) {
  switch (status) {
    case BatteryStatus::kNotCharging: return "Not charging";
    case BatteryStatus::kDischarging: return "Discharging";
    case BatteryStatus::kCharging: return "Charging";
    case BatteryStatus::kFull: return "Full";
    case BatteryStatus::kUnknown: break;
  }
  return "";
}

const char* BatteryHealthName(BatteryHealth health) {
  switch (health) {
    case BatteryHealth::kGood: return "Good";
    case BatteryHealth::kOverheat: return "Overheat";
    case BatteryHealth::kCold: return "Cold";
    case BatteryHealth::kDead: return "Dead";
    case BatteryHealth::kOverVoltage: return "Over voltage";
    case BatteryHealth::kFailure: return "Failure";
    case BatteryHealth::kUnknown: break;
  }
  return "";
}

std::unique_ptr<BatterySource> MakeSysfsBatterySource(ProcfsRoot root) {
  return std::make_unique<SysfsBatterySource>(std::move(root));
}

std::optional<double> BatteryPowerMw(const BatterySample& s) {
  if (!s.current_ua.has_value() || !s.voltage_uv.has_value()) {
    return std::nullopt;
  }
  const double amps = std::fabs(static_cast<double>(*s.current_ua)) / 1.0e6;
  const double volts = static_cast<double>(*s.voltage_uv) / 1.0e6;
  return amps * volts * 1000.0; // mW
}

std::optional<double> BatteryTimeToFullH(const BatterySample& s) {
  if (!s.status.has_value() || *s.status != BatteryStatus::kCharging) {
    return std::nullopt;
  }
  if (!s.level_percent.has_value() || !s.charge_full_uah.has_value() ||
      !s.current_ua.has_value()) {
    return std::nullopt;
  }
  const double current_ua = std::fabs(static_cast<double>(*s.current_ua));
  if (current_ua < static_cast<double>(kMinDeriveCurrentUa)) {
    return std::nullopt; // trickle/noise current: not derivable
  }
  const double full_uah = static_cast<double>(*s.charge_full_uah);
  const double remaining_uah =
      static_cast<double>(*s.level_percent) / 100.0 * full_uah;
  const double delta_uah = full_uah - remaining_uah;
  if (delta_uah <= 0.0) return std::nullopt; // nothing left to charge
  // uAh / uA == h (the micro- prefixes cancel).
  return delta_uah / current_ua;
}

std::optional<double> BatteryTimeToEmptyH(const BatterySample& s) {
  if (!s.status.has_value() || *s.status != BatteryStatus::kDischarging) {
    return std::nullopt;
  }
  if (!s.level_percent.has_value() || !s.charge_full_uah.has_value() ||
      !s.current_ua.has_value()) {
    return std::nullopt;
  }
  const double current_ua = std::fabs(static_cast<double>(*s.current_ua));
  if (current_ua < static_cast<double>(kMinDeriveCurrentUa)) {
    return std::nullopt;
  }
  const double remaining_uah = static_cast<double>(*s.level_percent) / 100.0 *
                               static_cast<double>(*s.charge_full_uah);
  if (remaining_uah <= 0.0) return std::nullopt; // already empty
  return remaining_uah / current_ua; // uAh / uA == h
}

} // namespace om