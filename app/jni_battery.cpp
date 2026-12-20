// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "app/jni_battery.h"

#include <android/log.h>
#include <jni.h>

#include <dlfcn.h>
#include <memory>
#include <optional>
#include <string>

namespace om::app {

namespace {

constexpr const char* kLogTag = "OpenMonitor";

// Cached by SetJavaVM (the app shell's sanctioned route: ANativeActivity::vm)
// or by JNI_OnLoad (only if the runtime ever loadLibrary's us — measured on
// API 37 it does not: NativeActivity dlopens the app library natively).
// JNI_GetCreatedJavaVMs via dlopen is a last-resort fallback that the
// restricted app linker namespace defeats (measured: "library not found").
JavaVM* g_java_vm = nullptr;
bool g_java_vm_probed = false;

// JNI_GetCreatedJavaVMs is a JNI-spec extension exported by the platform
// runtime; the NDK ships no stub library for it, so it is resolved via
// dlsym across the ART libraries an app process maps (libjavacore.so is
// the canonical home; the others are fallbacks for platform variation).
// Returns true when a JavaVM was captured.
bool ProbeJavaVMViaRuntime() {
  using GetCreatedVMsFn = jint (*)(JavaVM**, jsize, jsize*);
  constexpr const char* kCandidates[] = {
      "libjavacore.so", "libopenjdk.so", "libandroid_runtime.so", "libart.so"};
  for (const char* lib : kCandidates) {
    void* handle = ::dlopen(lib, RTLD_NOW | RTLD_NOLOAD);
    if (handle == nullptr) handle = ::dlopen(lib, RTLD_LAZY);
    if (handle == nullptr) {
      __android_log_print(ANDROID_LOG_WARN, kLogTag,
                          "battery jni: dlopen(%s) failed: %s", lib,
                          ::dlerror());
      continue;
    }
    auto get_vms = reinterpret_cast<GetCreatedVMsFn>(
        ::dlsym(handle, "JNI_GetCreatedJavaVMs"));
    if (get_vms == nullptr) {
      ::dlclose(handle);
      continue;
    }
    jsize count = 0;
    const jint probe_rc = get_vms(nullptr, 0, &count);
    const bool ok = probe_rc == JNI_OK && count >= 1 &&
                    get_vms(&g_java_vm, 1, &count) == JNI_OK &&
                    g_java_vm != nullptr;
    ::dlclose(handle); // refcount only; the runtime keeps it mapped
    if (ok) {
      __android_log_print(ANDROID_LOG_INFO, kLogTag,
                          "battery jni: JavaVM captured via %s", lib);
      return true;
    }
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "battery jni: %s has the symbol but no VM (rc=%d "
                        "count=%d)",
                        lib, probe_rc, count);
  }
  return false;
}

// android.os.BatteryManager public constants (stable framework values since
// API 5; the string extra keys below are the actual wire contract):
constexpr int kStatusNotCharging = 1;
constexpr int kStatusCharging = 2;
constexpr int kStatusDischarging = 3;
constexpr int kStatusFull = 5;

constexpr int kHealthGood = 2;
constexpr int kHealthOverheat = 3;
constexpr int kHealthDead = 4;
constexpr int kHealthOverVoltage = 5;
constexpr int kHealthUnspecifiedFailure = 6;
constexpr int kHealthCold = 7;

constexpr int kPluggedNone = 0;
constexpr int kPluggedAc = 1;
constexpr int kPluggedUsb = 2;
constexpr int kPluggedWireless = 4;

// Sticky-intent extra keys (android.os.BatteryManager.EXTRA_*). current_now
// and voltage are the platform's hidden extras — presence varies by build,
// so every read is hasExtra-guarded and stays "-" when absent (SPEC §7).
constexpr const char* kExtraLevel = "level";
constexpr const char* kExtraScale = "scale";
constexpr const char* kExtraStatus = "status";
constexpr const char* kExtraHealth = "health";
constexpr const char* kExtraTemperature = "temperature";
constexpr const char* kExtraPlugged = "plugged";
constexpr const char* kExtraCurrentNow = "current_now";
constexpr const char* kExtraVoltage = "voltage";

// Cached JNI handles + one-shot diagnostic flags. Initialization and Read()
// run on the UI thread only (DrawBatteryTab is the sole caller); no locking
// needed — documented here so future callers know the contract.
struct JniHandles {
  bool initialized = false;
  bool logged_no_runtime = false;   // JavaVM/handles unavailable
  bool logged_context_failure = false; // application/intent unavailable
  bool logged_extras_dump = false;  // one-shot sticky-intent extras dump
  bool logged_summary = false;      // one-shot first-sample summary
  jclass activity_thread_class = nullptr; // global refs (outlive the frame)
  jmethodID current_application = nullptr; // null marks "unusable"
  jclass application_class = nullptr;
  jmethodID register_receiver = nullptr;
  jclass intent_filter_class = nullptr;
  jmethodID intent_filter_ctor = nullptr;
  jclass intent_class = nullptr;
  jmethodID intent_has_extra = nullptr;
  jmethodID intent_get_int_extra = nullptr;
  jmethodID intent_get_extras = nullptr;
  jclass bundle_class = nullptr;
  jmethodID bundle_to_string = nullptr;
};
JniHandles g_h;

// Set once InitHandles has proven the platform classes/methods unusable —
// the source then degrades to all-unavailable (no retry, no crash).
bool g_handles_unusable = false;

std::optional<om::BatteryStatus> MapStatus(int status) {
  switch (status) {
    case kStatusNotCharging: return om::BatteryStatus::kNotCharging;
    case kStatusCharging: return om::BatteryStatus::kCharging;
    case kStatusDischarging: return om::BatteryStatus::kDischarging;
    case kStatusFull: return om::BatteryStatus::kFull;
    default: return std::nullopt; // unknown / future values
  }
}

std::optional<om::BatteryHealth> MapHealth(int health) {
  switch (health) {
    case kHealthGood: return om::BatteryHealth::kGood;
    case kHealthOverheat: return om::BatteryHealth::kOverheat;
    case kHealthDead: return om::BatteryHealth::kDead;
    case kHealthOverVoltage: return om::BatteryHealth::kOverVoltage;
    case kHealthUnspecifiedFailure: return om::BatteryHealth::kFailure;
    case kHealthCold: return om::BatteryHealth::kCold;
    default: return std::nullopt;
  }
}

// Resolve + cache the JNI handles. False (with the exception cleared) when a
// platform class/method is unavailable — the source then degrades to
// all-unavailable (current_application == nullptr marks unusable; no retry).
bool InitHandles(JNIEnv* env) {
  if (g_h.initialized) return true;
  g_h.initialized = true; // one-shot, even on failure

  auto fail = [&env](const char* what) {
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "battery jni: %s unavailable — degrading to '-'", what);
    if (env->ExceptionCheck()) env->ExceptionClear();
    g_handles_unusable = true;
    return false;
  };

  jclass at = env->FindClass("android/app/ActivityThread");
  if (at == nullptr) return fail("ActivityThread class");
  g_h.activity_thread_class = static_cast<jclass>(env->NewGlobalRef(at));
  env->DeleteLocalRef(at);
  g_h.current_application = env->GetStaticMethodID(
      g_h.activity_thread_class, "currentApplication",
      "()Landroid/app/Application;");
  if (g_h.current_application == nullptr) return fail("currentApplication method");

  jclass app_cls = env->FindClass("android/app/Application");
  if (app_cls == nullptr) return fail("Application class");
  g_h.application_class = static_cast<jclass>(env->NewGlobalRef(app_cls));
  env->DeleteLocalRef(app_cls);
  g_h.register_receiver = env->GetMethodID(
      g_h.application_class, "registerReceiver",
      "(Landroid/content/BroadcastReceiver;"
      "Landroid/content/IntentFilter;)Landroid/content/Intent;");
  if (g_h.register_receiver == nullptr) return fail("registerReceiver method");

  jclass filter_cls = env->FindClass("android/content/IntentFilter");
  if (filter_cls == nullptr) return fail("IntentFilter class");
  g_h.intent_filter_class = static_cast<jclass>(env->NewGlobalRef(filter_cls));
  env->DeleteLocalRef(filter_cls);
  g_h.intent_filter_ctor =
      env->GetMethodID(g_h.intent_filter_class, "<init>", "(Ljava/lang/String;)V");
  if (g_h.intent_filter_ctor == nullptr) return fail("IntentFilter constructor");

  jclass intent_cls = env->FindClass("android/content/Intent");
  if (intent_cls == nullptr) return fail("Intent class");
  g_h.intent_class = static_cast<jclass>(env->NewGlobalRef(intent_cls));
  env->DeleteLocalRef(intent_cls);
  g_h.intent_has_extra =
      env->GetMethodID(g_h.intent_class, "hasExtra", "(Ljava/lang/String;)Z");
  g_h.intent_get_int_extra = env->GetMethodID(
      g_h.intent_class, "getIntExtra", "(Ljava/lang/String;I)I");
  g_h.intent_get_extras =
      env->GetMethodID(g_h.intent_class, "getExtras", "()Landroid/os/Bundle;");
  if (g_h.intent_has_extra == nullptr || g_h.intent_get_int_extra == nullptr ||
      g_h.intent_get_extras == nullptr) {
    return fail("Intent extra methods");
  }

  jclass bundle_cls = env->FindClass("android/os/Bundle");
  if (bundle_cls == nullptr) return fail("Bundle class");
  g_h.bundle_class = static_cast<jclass>(env->NewGlobalRef(bundle_cls));
  env->DeleteLocalRef(bundle_cls);
  g_h.bundle_to_string =
      env->GetMethodID(g_h.bundle_class, "toString", "()Ljava/lang/String;");
  if (g_h.bundle_to_string == nullptr) return fail("Bundle.toString method");

  return true;
}

// hasExtra-guarded int extra; nullopt when absent or on exception (never
// guesses — SPEC §7).
std::optional<int> IntExtra(JNIEnv* env, jobject intent, const char* key) {
  const jstring jkey = env->NewStringUTF(key);
  if (jkey == nullptr) return std::nullopt;
  const jboolean has = env->CallBooleanMethod(intent, g_h.intent_has_extra, jkey);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    env->DeleteLocalRef(jkey);
    return std::nullopt;
  }
  std::optional<int> out;
  if (has) {
    const jint value =
        env->CallIntMethod(intent, g_h.intent_get_int_extra, jkey, -1);
    if (!env->ExceptionCheck()) out = static_cast<int>(value);
  }
  env->DeleteLocalRef(jkey);
  return out;
}

class JniBatterySource final : public om::BatterySource {
public:
  om::BatterySample Read() const override {
    om::BatterySample sample;

    // JavaVM route: SetJavaVM (app shell hands us ANativeActivity::vm —
    // the sanctioned route) or JNI_OnLoad; the dlsym probe is a fallback
    // the restricted app linker namespace defeats on API 37 (measured).
    if (g_java_vm == nullptr && !g_java_vm_probed) {
      g_java_vm_probed = true;
      ProbeJavaVMViaRuntime(); // logs its own outcome
    }
    if (g_java_vm == nullptr || g_handles_unusable) {
      if (!g_h.logged_no_runtime) {
        g_h.logged_no_runtime = true;
        __android_log_print(ANDROID_LOG_WARN, kLogTag,
                            "battery jni: no JavaVM/handles — all fields '-'");
      }
      return sample;
    }

    JNIEnv* env = nullptr;
    if (g_java_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) !=
        JNI_OK) {
      if (g_java_vm->AttachCurrentThread(&env, nullptr) != JNI_OK || env == nullptr) {
        __android_log_print(ANDROID_LOG_WARN, kLogTag,
                            "battery jni: AttachCurrentThread failed — '-'");
        return sample;
      }
    }
    if (!InitHandles(env)) return sample;

    // Application context (pure JNI; no Java sources — SPEC §4.1).
    jobject app = env->CallStaticObjectMethod(
        g_h.activity_thread_class, g_h.current_application);
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (app == nullptr) {
      if (!g_h.logged_context_failure) {
        g_h.logged_context_failure = true;
        __android_log_print(ANDROID_LOG_WARN, kLogTag,
                            "battery jni: currentApplication() unavailable — '-'");
      }
      return sample;
    }

    // Sticky BATTERY_CHANGED intent: registerReceiver(null, filter) returns
    // the last broadcast without delivering it.
    const jstring action =
        env->NewStringUTF("android.intent.action.BATTERY_CHANGED");
    jobject filter =
        env->NewObject(g_h.intent_filter_class, g_h.intent_filter_ctor, action);
    jobject intent = env->CallObjectMethod(app, g_h.register_receiver,
                                           /*receiver=*/nullptr, filter);
    env->DeleteLocalRef(filter);
    env->DeleteLocalRef(action);
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (intent == nullptr) {
      if (!g_h.logged_context_failure) {
        g_h.logged_context_failure = true;
        __android_log_print(ANDROID_LOG_WARN, kLogTag,
                            "battery jni: sticky BATTERY_CHANGED intent "
                            "unavailable — '-'");
      }
      env->DeleteLocalRef(app);
      return sample;
    }

    // One-shot extras dump (probe evidence: which keys this platform's
    // BatteryService publishes, with values for unit verification against
    // the sysfs ground truth).
    if (!g_h.logged_extras_dump) {
      g_h.logged_extras_dump = true;
      jobject extras = env->CallObjectMethod(intent, g_h.intent_get_extras);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
      } else if (extras != nullptr) {
        jstring extras_str = static_cast<jstring>(
            env->CallObjectMethod(extras, g_h.bundle_to_string));
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
        } else if (extras_str != nullptr) {
          const char* utf = env->GetStringUTFChars(extras_str, nullptr);
          __android_log_print(ANDROID_LOG_INFO, kLogTag,
                              "battery jni: sticky intent extras: %s",
                              utf != nullptr ? utf : "(null)");
          if (utf != nullptr) env->ReleaseStringUTFChars(extras_str, utf);
        }
        env->DeleteLocalRef(extras_str);
        env->DeleteLocalRef(extras);
      }
    }

    // level/scale -> percent (scale is 100 on shipping platforms, but honor
    // whatever the service reports).
    const std::optional<int> level = IntExtra(env, intent, kExtraLevel);
    const std::optional<int> scale = IntExtra(env, intent, kExtraScale);
    if (level.has_value() && scale.has_value() && *scale > 0) {
      sample.level_percent = (*level) * 100 / (*scale);
    }
    if (const std::optional<int> status = IntExtra(env, intent, kExtraStatus)) {
      sample.status = MapStatus(*status);
    }
    if (const std::optional<int> health = IntExtra(env, intent, kExtraHealth)) {
      sample.health = MapHealth(*health);
    }
    if (const std::optional<int> temp =
            IntExtra(env, intent, kExtraTemperature)) {
      sample.temp_c = static_cast<float>(*temp) / 10.0f; // 0.1 degC units
    }
    if (const std::optional<int> plugged = IntExtra(env, intent, kExtraPlugged)) {
      switch (*plugged) {
        case kPluggedNone:
          sample.ac_online = false;
          sample.usb_online = false;
          break;
        case kPluggedAc:
          sample.ac_online = true;
          sample.usb_online = false;
          break;
        case kPluggedUsb:
          sample.ac_online = false;
          sample.usb_online = true;
          break;
        case kPluggedWireless:
          // Wireless charging is neither AC- nor USB-mains from the app's
          // perspective; both report offline rather than guessing.
          sample.ac_online = false;
          sample.usb_online = false;
          break;
        default:
          break; // future plug types: leave unavailable
      }
    }
    // Hidden extras, hasExtra-guarded: published by some platforms only.
    // UNIT VERIFICATION (API 37 emulator, 2026-12-20): the "voltage" extra
    // is in mV — it read 5000 while the sysfs ground truth (voltage_now,
    // readable from shell) was 5000000 µV; converted to µV here. The
    // "current_now" extra is absent on this platform (stays "-"); where a
    // platform publishes it, µA is assumed (the sysfs current_now
    // convention) — flagged as unverified in the task report. Platforms
    // that publish neither leave the fields "-" (SPEC §7).
    sample.current_ua = IntExtra(env, intent, kExtraCurrentNow);
    if (const std::optional<int> voltage_mv =
            IntExtra(env, intent, kExtraVoltage)) {
      sample.voltage_uv = static_cast<std::int64_t>(*voltage_mv) * 1000;
    }

    // One-shot first-sample summary (probe evidence).
    if (!g_h.logged_summary) {
      g_h.logged_summary = true;
      __android_log_print(
          ANDROID_LOG_INFO, kLogTag,
          "battery jni: first sample: level=%s status=%s health=%s temp_c=%s "
          "ac=%s usb=%s current_ua=%s voltage_uv=%s",
          level.has_value() ? std::to_string(*level).c_str() : "-",
          sample.status.has_value() ? om::BatteryStatusName(*sample.status) : "-",
          sample.health.has_value() ? om::BatteryHealthName(*sample.health) : "-",
          sample.temp_c.has_value() ? std::to_string(*sample.temp_c).c_str() : "-",
          sample.ac_online.has_value() ? (*sample.ac_online ? "1" : "0") : "-",
          sample.usb_online.has_value() ? (*sample.usb_online ? "1" : "0") : "-",
          sample.current_ua.has_value() ? std::to_string(*sample.current_ua).c_str()
                                        : "-",
          sample.voltage_uv.has_value()
              ? std::to_string(*sample.voltage_uv).c_str()
              : "-");
    }

    env->DeleteLocalRef(intent);
    env->DeleteLocalRef(app);
    return sample;
  }

  const char* Name() const override { return "jni"; }
};

} // namespace

std::unique_ptr<om::BatterySource> MakeJniBatterySource() {
  return std::make_unique<JniBatterySource>();
}

void SetJavaVM(JavaVM* vm) {
  if (vm == nullptr) return;
  if (g_java_vm != vm) {
    g_java_vm = vm;
    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "battery jni: JavaVM received (ANativeActivity::vm)");
  }
}

} // namespace om::app

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* /*reserved*/) {
  om::app::g_java_vm = vm; // anonymous-namespace cache, internal linkage
  __android_log_print(ANDROID_LOG_INFO, "OpenMonitor",
                      "battery jni: JNI_OnLoad — JavaVM cached");
  return JNI_VERSION_1_6;
}