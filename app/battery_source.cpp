// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "app/battery_source.h"

#include <android/log.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <memory>
#include <optional>
#include <string>

#include "app/jni_battery.h"
#include "core/battery.h"
#include "ui/tabs/tab_battery.h"

#include <android/native_activity.h> // ANativeActivity (InitBattery)

namespace om::app {

namespace {

constexpr const char* kLogTag = "OpenMonitor";

// One-shot diagnostic of the power_supply tree for the startup probe log:
// distinguishes "denied" (EACCES — e.g. an SELinux policy refusal) from
// "absent" (ENOENT) and counts the supply directories found. The collector
// itself stays free of diagnostics; this is the app layer's evidence trail
// for the data-source decision (SPEC §4.4 probe-first workflow).
struct SupplyDirProbe {
  int errno_value = 0; // errno from opendir (0 = success)
  int supply_count = 0;
};

SupplyDirProbe ProbeSupplyDir() {
  SupplyDirProbe probe;
  DIR* dir = ::opendir("/sys/class/power_supply");
  if (dir == nullptr) {
    probe.errno_value = errno;
    return probe;
  }
  while (const dirent* ent = ::readdir(dir)) {
    const std::string_view name{ent->d_name};
    if (name != "." && name != "..") ++probe.supply_count;
  }
  ::closedir(dir);
  return probe;
}

// One-shot diagnostic: can the app context read a conventional node path
// DIRECTLY (bypassing directory enumeration)? The collector itself only
// reads via enumeration (honest discovery), but this tells the probe report
// whether the refusal is enumeration-only (tclass=dir) or covers sysfs file
// reads too — the difference decides whether a conventional-path fallback
// is even measurable, let alone justified.
void ProbeDirectNodeRead(const char* path) {
  FILE* f = ::fopen(path, "re");
  if (f == nullptr) {
    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "battery probe: direct read %s -> errno=%d (%s)", path,
                        errno, strerror(errno));
    return;
  }
  char buf[64];
  const std::string line{::fgets(buf, sizeof(buf), f) != nullptr ? buf : ""};
  ::fclose(f);
  __android_log_print(ANDROID_LOG_INFO, kLogTag,
                      "battery probe: direct read %s -> OK '%s'", path,
                      line.c_str());
}

template <typename T>
std::string OptStr(const std::optional<T>& value) {
  if (!value.has_value()) return "-";
  return std::to_string(*value);
}

std::string DescribeSample(const om::BatterySample& s) {
  std::string out;
  auto append = [&out](const char* label, const std::string& value) {
    if (!out.empty()) out += ' ';
    out += label;
    out += '=';
    out += value;
  };
  append("level",
         s.level_percent.has_value() ? (OptStr(s.level_percent) + "%")
                                     : std::string("-"));
  append("status", s.status.has_value() ? om::BatteryStatusName(*s.status) : "-");
  append("health", s.health.has_value() ? om::BatteryHealthName(*s.health) : "-");
  append("current_ua", OptStr(s.current_ua));
  append("voltage_uv", OptStr(s.voltage_uv));
  append("temp_c", s.temp_c.has_value() ? std::to_string(*s.temp_c) : "-");
  append("charge_full_uah", OptStr(s.charge_full_uah));
  append("ac_online", s.ac_online.has_value() ? (*s.ac_online ? "1" : "0") : "-");
  append("usb_online", s.usb_online.has_value() ? (*s.usb_online ? "1" : "0") : "-");
  append("tech", s.technology.value_or("-"));
  return out;
}

// True when the sysfs path produced at least one usable metric — the
// criterion for "the pure-native path is sufficient" (everything else stays
// "-" per SPEC §7).
bool SysfsUsable(const om::BatterySample& s) {
  return s.level_percent.has_value() || s.status.has_value() ||
         s.health.has_value() || s.current_ua.has_value() ||
         s.voltage_uv.has_value() || s.temp_c.has_value() ||
         s.technology.has_value() || s.ac_online.has_value() ||
         s.usb_online.has_value();
}

bool g_registered = false;

} // namespace

void RegisterBatterySource() {
  if (g_registered) return;
  g_registered = true;

  // Pure-native path (SPEC §4.4): POSIX sysfs collector, default /sys root.
  std::shared_ptr<om::BatterySource> source = om::MakeSysfsBatterySource();
  const om::BatterySample probe = source->Read(); // one-shot probe read

  const SupplyDirProbe dir = ProbeSupplyDir();
  __android_log_print(ANDROID_LOG_INFO, kLogTag,
                      "battery probe: /sys/class/power_supply opendir errno=%d "
                      "supplies=%d source=%s sample: %s",
                      dir.errno_value, dir.supply_count, source->Name(),
                      DescribeSample(probe).c_str());
  // Direct-path diagnostics (enumeration vs file-read distinction).
  ProbeDirectNodeRead("/sys/class/power_supply/battery/capacity");
  ProbeDirectNodeRead("/sys/class/power_supply/battery/status");
  ProbeDirectNodeRead("/sys/class/power_supply/ac/online");

  if (!SysfsUsable(probe)) {
    // Documented escape-hatch rule (SPEC §4.1): C-side JNI only after the
    // pure-native path is proven insufficient. MEASURED on the API 37
    // emulator (untrusted_app): /sys/class/power_supply directory
    // enumeration AND direct conventional-path reads both fail EACCES,
    // with avc denials for tcontext=sysfs:s0 (dir read) and
    // tcontext=sysfs_batteryinfo:s0 (dir search) — see the probe log above
    // and logcat. The JNI BatteryManager source is therefore registered;
    // it stays lazy (first Read resolves the JavaVM/Application), and every
    // field it cannot obtain renders as "-" (SPEC §7).
    source = om::app::MakeJniBatterySource();
    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "battery: sysfs path proven insufficient (see probe "
                        "above) — JNI BatteryManager source registered");
  }

  om::ui::SetBatterySource(std::move(source));
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "battery: source registered");
}

void InitBattery(const ANativeActivity* activity) {
  if (activity == nullptr) return;
  // The framework fills ANativeActivity::vm via GetJavaVM before launching
  // the app (verified against the API 37 platform source); hand it to the
  // JNI source so its lazy first Read() can attach.
  om::app::SetJavaVM(activity->vm);
}

namespace {
// Static registrar: runs when the app library is dlopened (before
// android_main), so the BATT tab has its source from the first frame. The
// registration touches no ImGui/EGL state — safe at this point.
struct BatteryRegistrar {
  BatteryRegistrar() { RegisterBatterySource(); }
};
BatteryRegistrar g_battery_registrar;
} // namespace

} // namespace om::app