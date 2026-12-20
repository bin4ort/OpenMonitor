// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Android-side battery source wiring (issue #16).
//
// The BATT tab consumes om::BatterySource (core/battery.h), decoupled from
// IDataSource — battery data does not flow through the sampler in v1. This
// translation unit owns the process-lifetime source selection:
//
//   1. Pure-native path first (SPEC §4.4): the POSIX /sys/class/power_supply
//      collector (core/battery.cpp), injectable root, fixture-tested.
//   2. JNI BatteryManager escape hatch (app/jni_battery.*) — permitted only
//      after the pure-native path is PROVEN insufficient (documented rule,
//      SPEC §4.1). Measured on the API 37 emulator: power_supply is
//      SELinux-denied for unprivileged apps (EACCES on enumeration AND
//      conventional paths; avc denials for sysfs:s0 / sysfs_batteryinfo:s0),
//      so the JNI source takes over there. The startup probe below logs the
//      evidence (this log line + logcat avc denials) for that decision.
//
// Registration happens via a static registrar at library load (the app
// library is dlopened by NativeActivity before android_main runs), so no
// app-shell change is needed. RegisterBatterySource() is idempotent and
// public for future explicit wiring.
#pragma once

struct ANativeActivity; // android/native_activity.h (app layer only)

namespace om::app {

// Probe the platform, pick the battery source, and register it with the UI
// layer (om::ui::SetBatterySource). Idempotent; safe to call more than once.
// Logs the probe outcome under the "OpenMonitor" tag. Runs at library load
// (static registrar); the JNI fallback's JavaVM arrives later via
// InitBattery().
void RegisterBatterySource();

// Hands the framework-provided ANativeActivity to the wiring (call from the
// app shell's Init once g_app is set). Its `vm` field is the sanctioned
// pure-native route to JNI on NativeActivity (the framework fills it via
// GetJavaVM before launching the app — verified against the API 37 platform
// source); the JNI BatteryManager fallback needs it. Null-safe, idempotent.
void InitBattery(const ANativeActivity* activity);

} // namespace om::app