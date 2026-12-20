// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// JNI BatteryManager escape hatch (issue #16) — the documented fallback for
// when the pure-native /sys/class/power_supply path is insufficient
// (SPEC §4.1: "C-side JNI calls only ... only after a pure-native
// workaround is documented as insufficient").
//
// WHY THIS EXISTS (measured, not assumed — API 37 emulator, untrusted_app
// context, 2026-12-20): /sys/class/power_supply is SELinux-denied for
// unprivileged apps on this platform — directory enumeration AND direct
// conventional-path reads both fail with EACCES; logcat carries avc
// denials for tcontext=sysfs:s0 (dir read) and tcontext=sysfs_batteryinfo
// (dir search). The startup probe in app/battery_source.cpp logs this
// evidence; the sysfs collector stays in the tree because other devices /
// future policy may allow it (it is the preferred path whenever usable).
//
// WHAT THIS PROVIDES: BatteryManager's sticky BATTERY_CHANGED intent via
// pure C-side JNI (no Java sources): level (level/scale), status, health,
// temperature, and charger state (plugged -> AC/USB). current_now/voltage
// are attempted via the intent extras when present (hasExtra-guarded;
// availability varies by platform) and stay "-" otherwise (SPEC §7).
// Per-app battery usage is impossible unprivileged and is NOT attempted.
//
// Threading: Read() runs on the UI thread only; the JavaVM is cached from
// JNI_OnLoad and the calling thread is attached via GetEnv/AttachCurrentThread.
#pragma once

#include <jni.h>
#include <memory>

#include "core/battery.h"

namespace om::app {

// The JNI BatteryManager source. Reads are lazy: the JavaVM/Application
// handles are resolved on the first Read(), so construction is safe even
// before the runtime is up (the app shell registers at library load).
[[nodiscard]] std::unique_ptr<om::BatterySource> MakeJniBatterySource();

// Hands the process JavaVM to the JNI source. The app shell calls this with
// ANativeActivity::vm at init — the sanctioned pure-native route on
// NativeActivity, whose library load dlopens the app library natively and
// therefore never invokes JNI_OnLoad (measured on API 37). Null-safe and
// idempotent; a later non-null vm wins (single VM per process).
void SetJavaVM(JavaVM* vm);

} // namespace om::app