// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Notification delivery — the JNI half of the notification feature.
//
// The pure rules engine (core/notify_rules.h) emits NotifyEvent records and
// hands each one to a om::notify::NotificationSink. This header wires that sink
// to the Android notification system through pure C-side JNI (no Java/Kotlin
// sources — SPEC §4.1 / AGENTS.md standing rule 2).
//
// HOST-SAFETY (hard requirement)
// ------------------------------
// This header MUST stay compilable on the host (no <jni.h>, no Android
// headers). Host tests link om_core + om_ui only — they never link app/ — so
// everything a test needs from here has to be either a declaration or
// header-only inline code. Concretely:
//   * The setters below take opaque void* pointers; the .cpp casts them to
//     JavaVM*/jobject. That keeps <jni.h> out of this header entirely.
//   * RecordingNotificationSink is fully inline so host tests can drive the
//     complete engine -> sink pipeline without linking the app layer.
//   * JniNotificationSink is declaration-only here; its implementation lives in
//     notification_delivery.cpp behind #if defined(__ANDROID__). Host code must
//     not instantiate it (it would be an undefined symbol); use the recording
//     fake instead.
//
// ASSEMBLY (the parent wires this in app/native_entry.cpp — not done here)
// -----------------------------------------------------------------------
//   #include "app/notification_delivery.h"
//   ...
//   // Inside Init(android_app* app), alongside om::app::InitBattery:
//   om::app::SetNotificationJavaVM(app->activity->vm);     // ANativeActivity::vm
//   om::app::SetNotificationContext(app->activity->clazz); // Activity is a Context
//
//   ANativeActivity::vm is the sanctioned JNI route on NativeActivity: the
//   library load is a native dlopen, so JNI_OnLoad is never invoked (measured
//   on API 37 — see app/jni_battery.cpp). The framework fills `vm` via
//   GetJavaVM before the app starts. `clazz` is the android.app.Activity, which
//   is itself a android.content.Context — enough for NotificationManager and
//   Notification.Builder. JNI_OnLoad is already defined in app/jni_battery.cpp;
//   a second definition in this library would be a duplicate symbol, so this
//   translation unit deliberately does NOT define one.
//
// Permission model (SPEC §1 principle 3, §8)
// ------------------------------------------
// POST_NOTIFICATIONS is the single user-grantable permission the manifest may
// declare. On API 33+ delivery is skipped (events stay in the in-app queue)
// until the user grants it; below API 33 no permission exists and delivery
// proceeds. Everything else works without the grant.

#pragma once

#include <cstddef>
#include <vector>

#include "core/notify_rules.h"

namespace om::app {

// Hands the process JavaVM to the notification sink. The app shell calls this
// with ANativeActivity::vm at init (the sanctioned pure-native route — see the
// assembly note above). Null-safe and idempotent; a later non-null vm wins
// (single VM per process). Deliberately NOT named SetJavaVM: that symbol is
// already taken by app/jni_battery.h, and a same-name/same-signature function
// in this library would be a duplicate symbol at link time.
void SetNotificationJavaVM(void* java_vm);

// Hands the android.content.Context to the notification sink. The app shell
// calls this with app->activity->clazz (the Activity, which is a Context). The
// pointer is captured as a JNI global reference immediately (a local reference
// would dangle once the caller's JNI frame ends), so it outlives the call.
// Null-safe; a later non-null context wins.
void SetNotificationContext(void* context);

// Delivers each NotifyEvent as an Android system notification over JNI.
// Declared here (the signature carries no JNI types, so the header stays
// host-safe) and implemented in notification_delivery.cpp under
// #if defined(__ANDROID__). On host builds the method is not linked — do not
// instantiate this class off-device; use RecordingNotificationSink instead.
class JniNotificationSink final : public om::notify::NotificationSink {
public:
  void OnNotification(const om::notify::NotifyEvent& event) override;
};

// In-memory recording fake for the notification sink. Captures every delivered
// event verbatim so tests (and on-device diagnostics) can assert on the full
// engine -> sink pipeline without a JVM. Header-only (inline) precisely so host
// tests can use it without linking app/. Not thread-safe; evaluation is
// single-threaded per the engine's threading contract.
class RecordingNotificationSink final : public om::notify::NotificationSink {
public:
  void OnNotification(const om::notify::NotifyEvent& event) override {
    events_.push_back(event);
  }

  // Delivered events, in delivery order (oldest first).
  [[nodiscard]] const std::vector<om::notify::NotifyEvent>& events() const {
    return events_;
  }
  [[nodiscard]] std::size_t count() const { return events_.size(); }
  void Clear() { events_.clear(); }

private:
  std::vector<om::notify::NotifyEvent> events_;
};

}  // namespace om::app