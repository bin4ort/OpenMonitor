// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Notification delivery — JNI implementation (the Android half). See
// app/notification_delivery.h for the contract, host-safety rules, and the
// assembly notes. Compiled only for Android builds; host builds never link
// this TU (the header keeps everything a host test needs inline/declarative).
//
// Pattern reference: app/jni_battery.cpp — same sanctioned JavaVM route
// (ANativeActivity::vm handed over by the app shell), same one-shot
// degradation discipline (never crash, never retry a proven failure, log
// once). Deliberately NO JNI_OnLoad here: that symbol is already defined in
// app/jni_battery.cpp and a second definition would be a duplicate symbol.

#include "app/notification_delivery.h"

#if defined(__ANDROID__)

#include <android/log.h>
#include <jni.h>

namespace om::app {

namespace {

constexpr const char* kLogTag = "OpenMonitor";

// Cached by SetNotificationJavaVM (ANativeActivity::vm — the sanctioned
// route; JNI_OnLoad never runs for a natively dlopened library on API 37).
JavaVM* g_notify_vm = nullptr;

// Raw Context pointer from SetNotificationContext. Global-ref'd lazily on
// first delivery: the setter may run on a thread without a JNIEnv, and the
// Activity object lives for the process lifetime anyway.
jobject g_context_raw = nullptr;
jobject g_context_global = nullptr;

// Notification channel identity, created once per process on first delivery.
constexpr const char* kChannelId = "openmonitor_alerts";
constexpr const char* kChannelName = "OpenMonitor alerts";
constexpr int kImportanceDefault = 3; // NotificationManager.IMPORTANCE_DEFAULT

constexpr const char* kPermPostNotifications =
    "android.permission.POST_NOTIFICATIONS";

// Small-icon fallbacks, tried in order via Resources.getIdentifier:
// the app's own launcher icon, then a framework alert icon (always present).
constexpr const char* kIconNameApp = "ic_launcher";
constexpr const char* kIconTypeApp = "mipmap";
constexpr const char* kIconNameFallback = "ic_dialog_alert";
constexpr const char* kIconTypeFallback = "drawable";
constexpr const char* kIconPkgFallback = "android";

struct JniHandles {
  bool initialized = false;
  bool unusable = false; // platform classes/methods proven unavailable
  bool channel_attempted = false;
  bool logged_no_vm = false;
  bool logged_no_context = false;
  bool logged_permission = false; // one-shot "not granted" note
  bool logged_manager = false;
  bool logged_icon = false;

  jclass build_class = nullptr;
  jfieldID build_sdk_int = nullptr;

  jclass context_class = nullptr;
  jmethodID context_get_system_service = nullptr;
  jmethodID context_get_package_name = nullptr;
  jmethodID context_check_permission = nullptr;
  jmethodID context_get_resources = nullptr;

  jclass nm_class = nullptr;
  jmethodID nm_create_channel = nullptr;
  jmethodID nm_notify = nullptr;

  jclass channel_class = nullptr;
  jmethodID channel_ctor = nullptr;

  jclass builder_class = nullptr;
  jmethodID builder_ctor = nullptr;
  jmethodID builder_set_small_icon = nullptr;
  jmethodID builder_set_content_title = nullptr;
  jmethodID builder_set_content_text = nullptr;
  jmethodID builder_build = nullptr;

  jclass resources_class = nullptr;
  jmethodID resources_get_identifier = nullptr;
};
JniHandles g_h;

// Monotonic notification id (each alert gets its own shade entry). Single
// evaluating thread per the engine's threading contract — no atomics needed.
int g_notify_id = 1;

// Resolve + cache the JNI handles once. False (exception cleared, one-shot
// log) when a platform class/method is unavailable — delivery then degrades
// to queue-only (events stay in the in-app queue; SPEC §7).
bool InitHandles(JNIEnv* env) {
  if (g_h.initialized) return !g_h.unusable;
  g_h.initialized = true;

  auto fail = [&env](const char* what) {
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "notify jni: %s unavailable — delivery degraded to "
                        "queue-only",
                        what);
    if (env->ExceptionCheck()) env->ExceptionClear();
    g_h.unusable = true;
    return false;
  };

  jclass build = env->FindClass("android/os/Build");
  if (build == nullptr) return fail("android.os.Build");
  g_h.build_class = static_cast<jclass>(env->NewGlobalRef(build));
  env->DeleteLocalRef(build);
  g_h.build_sdk_int =
      env->GetStaticFieldID(g_h.build_class, "SDK_INT", "I");
  if (g_h.build_sdk_int == nullptr) return fail("Build.SDK_INT");

  jclass ctx = env->FindClass("android/content/Context");
  if (ctx == nullptr) return fail("android.content.Context");
  g_h.context_class = static_cast<jclass>(env->NewGlobalRef(ctx));
  env->DeleteLocalRef(ctx);
  g_h.context_get_system_service = env->GetMethodID(
      g_h.context_class, "getSystemService",
      "(Ljava/lang/String;)Ljava/lang/Object;");
  g_h.context_get_package_name = env->GetMethodID(
      g_h.context_class, "getPackageName", "()Ljava/lang/String;");
  g_h.context_check_permission = env->GetMethodID(
      g_h.context_class, "checkSelfPermission", "(Ljava/lang/String;)I");
  g_h.context_get_resources = env->GetMethodID(
      g_h.context_class, "getResources",
      "()Landroid/content/res/Resources;");
  if (g_h.context_get_system_service == nullptr ||
      g_h.context_get_package_name == nullptr ||
      g_h.context_check_permission == nullptr ||
      g_h.context_get_resources == nullptr) {
    return fail("Context methods");
  }

  jclass nm = env->FindClass("android/app/NotificationManager");
  if (nm == nullptr) return fail("android.app.NotificationManager");
  g_h.nm_class = static_cast<jclass>(env->NewGlobalRef(nm));
  env->DeleteLocalRef(nm);
  g_h.nm_create_channel = env->GetMethodID(
      g_h.nm_class, "createNotificationChannel",
      "(Landroid/app/NotificationChannel;)V");
  g_h.nm_notify =
      env->GetMethodID(g_h.nm_class, "notify", "(ILandroid/app/Notification;)V");
  if (g_h.nm_create_channel == nullptr || g_h.nm_notify == nullptr) {
    return fail("NotificationManager methods");
  }

  jclass channel = env->FindClass("android/app/NotificationChannel");
  if (channel == nullptr) return fail("android.app.NotificationChannel");
  g_h.channel_class = static_cast<jclass>(env->NewGlobalRef(channel));
  env->DeleteLocalRef(channel);
  g_h.channel_ctor = env->GetMethodID(
      g_h.channel_class, "<init>",
      "(Ljava/lang/String;Ljava/lang/CharSequence;I)V");
  if (g_h.channel_ctor == nullptr) return fail("NotificationChannel ctor");

  jclass builder = env->FindClass("android/app/Notification$Builder");
  if (builder == nullptr) return fail("android.app.Notification.Builder");
  g_h.builder_class = static_cast<jclass>(env->NewGlobalRef(builder));
  env->DeleteLocalRef(builder);
  g_h.builder_ctor = env->GetMethodID(
      g_h.builder_class, "<init>",
      "(Landroid/content/Context;Ljava/lang/String;)V");
  g_h.builder_set_small_icon = env->GetMethodID(
      g_h.builder_class, "setSmallIcon", "(I)Landroid/app/Notification$Builder;");
  g_h.builder_set_content_title = env->GetMethodID(
      g_h.builder_class, "setContentTitle",
      "(Ljava/lang/CharSequence;)Landroid/app/Notification$Builder;");
  g_h.builder_set_content_text = env->GetMethodID(
      g_h.builder_class, "setContentText",
      "(Ljava/lang/CharSequence;)Landroid/app/Notification$Builder;");
  g_h.builder_build = env->GetMethodID(
      g_h.builder_class, "build", "()Landroid/app/Notification;");
  if (g_h.builder_ctor == nullptr || g_h.builder_set_small_icon == nullptr ||
      g_h.builder_set_content_title == nullptr ||
      g_h.builder_set_content_text == nullptr ||
      g_h.builder_build == nullptr) {
    return fail("Notification.Builder methods");
  }

  jclass res = env->FindClass("android/content/res/Resources");
  if (res == nullptr) return fail("android.content.res.Resources");
  g_h.resources_class = static_cast<jclass>(env->NewGlobalRef(res));
  env->DeleteLocalRef(res);
  g_h.resources_get_identifier = env->GetMethodID(
      g_h.resources_class, "getIdentifier",
      "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)I");
  if (g_h.resources_get_identifier == nullptr) {
    return fail("Resources.getIdentifier");
  }

  return true;
}

// Ensure the Context is globally referenced. True when usable.
bool EnsureContext(JNIEnv* env) {
  if (g_context_global != nullptr) return true;
  if (g_context_raw == nullptr) {
    if (!g_h.logged_no_context) {
      g_h.logged_no_context = true;
      __android_log_print(ANDROID_LOG_WARN, kLogTag,
                          "notify jni: no Context — delivery degraded to "
                          "queue-only");
    }
    return false;
  }
  g_context_global = static_cast<jobject>(env->NewGlobalRef(g_context_raw));
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "notify jni: Context global-ref failed — queue-only");
    return false;
  }
  return true;
}

jint SdkInt(JNIEnv* env) {
  return env->GetStaticIntField(g_h.build_class, g_h.build_sdk_int);
}

// True when delivery is allowed: API < 33 needs no permission; API 33+
// requires the user grant (POST_NOTIFICATIONS), checked once per delivery.
bool PermissionOk(JNIEnv* env) {
  if (SdkInt(env) < 33) return true;
  const jstring perm = env->NewStringUTF(kPermPostNotifications);
  if (perm == nullptr) return false;
  const jint granted = env->CallIntMethod(g_context_global,
                                          g_h.context_check_permission, perm);
  env->DeleteLocalRef(perm);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return false;
  }
  if (granted != 0) { // PackageManager.PERMISSION_GRANTED == 0
    if (!g_h.logged_permission) {
      g_h.logged_permission = true;
      __android_log_print(
          ANDROID_LOG_WARN, kLogTag,
          "notify jni: POST_NOTIFICATIONS not granted — events stay in the "
          "in-app queue until the user allows notifications");
    }
    return false;
  }
  return true;
}

// Resolve a small-icon resource id: app launcher icon first, framework
// alert icon as fallback. 0 when neither resolves (caller then skips the
// icon — best effort, logged once).
jint ResolveIconId(JNIEnv* env) {
  jobject resources = env->CallObjectMethod(
      g_context_global, g_h.context_get_resources);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return 0;
  }
  jstring pkg = static_cast<jstring>(env->CallObjectMethod(
      g_context_global, g_h.context_get_package_name));
  jint id = 0;
  const jstring name_app = env->NewStringUTF(kIconNameApp);
  const jstring type_app = env->NewStringUTF(kIconTypeApp);
  if (name_app != nullptr && type_app != nullptr && pkg != nullptr) {
    id = env->CallIntMethod(resources, g_h.resources_get_identifier, name_app,
                            type_app, pkg);
  }
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    id = 0;
  }
  if (id == 0) {
    const jstring name_fb = env->NewStringUTF(kIconNameFallback);
    const jstring type_fb = env->NewStringUTF(kIconTypeFallback);
    const jstring pkg_fb = env->NewStringUTF(kIconPkgFallback);
    if (name_fb != nullptr && type_fb != nullptr && pkg_fb != nullptr) {
      id = env->CallIntMethod(resources, g_h.resources_get_identifier, name_fb,
                              type_fb, pkg_fb);
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      id = 0;
    }
    env->DeleteLocalRef(name_fb);
    env->DeleteLocalRef(type_fb);
    env->DeleteLocalRef(pkg_fb);
  }
  env->DeleteLocalRef(name_app);
  env->DeleteLocalRef(type_app);
  if (pkg != nullptr) env->DeleteLocalRef(pkg);
  if (resources != nullptr) env->DeleteLocalRef(resources);
  if (id == 0 && !g_h.logged_icon) {
    g_h.logged_icon = true;
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "notify jni: no small-icon resource resolved — "
                        "posting without icon (may be rejected on some "
                        "platforms)");
  }
  return id;
}

// Create the alert channel once per process. Failures degrade (logged once).
void EnsureChannel(JNIEnv* env, jobject manager) {
  if (g_h.channel_attempted) return;
  g_h.channel_attempted = true;
  const jstring id = env->NewStringUTF(kChannelId);
  const jstring name = env->NewStringUTF(kChannelName);
  if (id == nullptr || name == nullptr) {
    if (id != nullptr) env->DeleteLocalRef(id);
    if (name != nullptr) env->DeleteLocalRef(name);
    return;
  }
  jobject channel = env->NewObject(g_h.channel_class, g_h.channel_ctor, id,
                                   name, kImportanceDefault);
  env->DeleteLocalRef(id);
  env->DeleteLocalRef(name);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return;
  }
  env->CallVoidMethod(manager, g_h.nm_create_channel, channel);
  if (env->ExceptionCheck()) env->ExceptionClear();
  env->DeleteLocalRef(channel);
}

} // namespace

void SetNotificationJavaVM(void* java_vm) {
  auto* vm = static_cast<JavaVM*>(java_vm);
  if (vm == nullptr) return;
  if (g_notify_vm != vm) {
    g_notify_vm = vm;
    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "notify jni: JavaVM received (ANativeActivity::vm)");
  }
}

void SetNotificationContext(void* context) {
  if (context == nullptr) return;
  g_context_raw = static_cast<jobject>(context);
  // A later non-null context wins (matches the JavaVM setter's policy).
}

void JniNotificationSink::OnNotification(const om::notify::NotifyEvent& event) {
  if (g_notify_vm == nullptr) {
    if (!g_h.logged_no_vm) {
      g_h.logged_no_vm = true;
      __android_log_print(ANDROID_LOG_WARN, kLogTag,
                          "notify jni: no JavaVM — delivery degraded to "
                          "queue-only");
    }
    return;
  }

  JNIEnv* env = nullptr;
  if (g_notify_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) !=
      JNI_OK) {
    if (g_notify_vm->AttachCurrentThread(&env, nullptr) != JNI_OK ||
        env == nullptr) {
      __android_log_print(ANDROID_LOG_WARN, kLogTag,
                          "notify jni: AttachCurrentThread failed — "
                          "queue-only");
      return;
    }
  }
  if (!InitHandles(env) || !EnsureContext(env) || !PermissionOk(env)) {
    return; // degraded states already logged (once)
  }

  const jstring service = env->NewStringUTF("notification");
  jobject manager = env->CallObjectMethod(g_context_global,
                                          g_h.context_get_system_service,
                                          service);
  env->DeleteLocalRef(service);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    manager = nullptr;
  }
  if (manager == nullptr) {
    if (!g_h.logged_manager) {
      g_h.logged_manager = true;
      __android_log_print(ANDROID_LOG_WARN, kLogTag,
                          "notify jni: NotificationManager unavailable — "
                          "queue-only");
    }
    return;
  }

  EnsureChannel(env, manager);

  const jstring channel_id = env->NewStringUTF(kChannelId);
  const jstring title = env->NewStringUTF("OpenMonitor");
  const jstring text = env->NewStringUTF(event.message);
  jobject builder = nullptr;
  if (channel_id != nullptr && title != nullptr && text != nullptr) {
    builder = env->NewObject(g_h.builder_class, g_h.builder_ctor,
                             g_context_global, channel_id);
  }
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    builder = nullptr;
  }
  if (builder == nullptr) {
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "notify jni: Builder construction failed — "
                        "queue-only");
  } else {
    const jint icon = ResolveIconId(env);
    if (icon != 0) {
      jobject r = env->CallObjectMethod(
          builder, g_h.builder_set_small_icon, icon);
      if (r != nullptr) env->DeleteLocalRef(r);
      if (env->ExceptionCheck()) env->ExceptionClear();
    }
    jobject r1 = env->CallObjectMethod(builder,
                                       g_h.builder_set_content_title, title);
    if (r1 != nullptr) env->DeleteLocalRef(r1);
    jobject r2 = env->CallObjectMethod(builder,
                                       g_h.builder_set_content_text, text);
    if (r2 != nullptr) env->DeleteLocalRef(r2);
    if (env->ExceptionCheck()) env->ExceptionClear();

    jobject notification =
        env->CallObjectMethod(builder, g_h.builder_build);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      notification = nullptr;
    }
    if (notification != nullptr) {
      env->CallVoidMethod(manager, g_h.nm_notify,
                          static_cast<jint>(g_notify_id++), notification);
      if (env->ExceptionCheck()) env->ExceptionClear();
      env->DeleteLocalRef(notification);
    }
    env->DeleteLocalRef(builder);
  }

  env->DeleteLocalRef(channel_id);
  env->DeleteLocalRef(title);
  env->DeleteLocalRef(text);
  env->DeleteLocalRef(manager);
}

} // namespace om::app

#endif // defined(__ANDROID__)