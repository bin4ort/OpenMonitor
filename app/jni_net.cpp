// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// NET TrafficStats JNI bridge (issue #2) — implementation of app/jni_net.h.
// Read that header first: it carries the full rationale (the measured
// SELinux denials that make this the sanctioned pure-native fallback, the
// SPEC §4.1/§7 references, and the assembly note for the app shell).
//
// Structure (mirrors app/jni_battery.cpp exactly):
//   * JavaVM cache filled by SetNetTrafficJavaVM (ANativeActivity::vm — the
//     sanctioned route; JNI_OnLoad never runs for a natively dlopened
//     NativeActivity library, measured on API 37). The dlsym probe
//     (JNI_GetCreatedJavaVMs) is kept as the last-resort fallback the
//     restricted app linker namespace defeats — same finding, same code
//     shape as the battery bridge.
//   * Lazy one-shot handle init (FindClass + GetStaticMethodID), global
//     refs for the class, one-shot diagnostic flags, ExceptionCheck +
//     ExceptionClear around every call (a throwing platform call degrades
//     to "unavailable", never propagates — SPEC §7).
//   * NO JNI_OnLoad here: that symbol is already defined in
//     app/jni_battery.cpp; a second definition in this library would be a
//     duplicate symbol at link time (same rule as
//     app/notification_delivery.cpp).
//
// The host half (#else) is the degradation contract from the header: the
// readers report unavailable (nullopt / empty) and the setter is a no-op,
// so host builds and tests stay green and nothing ever crashes. The host
// test TU pulls this file in textually (tests link om_core + om_ui only —
// the same convention as tests/test_core_data_source.cpp).
#include "app/jni_net.h"

#if defined(__ANDROID__)

#include <android/log.h>
#include <jni.h>

#include <dlfcn.h>
#include <ifaddrs.h>

#include <string>
#include <utility>
#include <vector>

namespace om::app {

namespace {

constexpr const char* kLogTag = "OpenMonitor";

// Cached by SetNetTrafficJavaVM (the app shell's sanctioned route:
// ANativeActivity::vm) or by the dlsym probe below. Threading contract
// (same as app/jni_battery.cpp): SetNetTrafficJavaVM runs on the UI thread
// at init, before the sampler thread starts; the readers run on the sampler
// thread only (CoreDataSource::MapNet). Single writer, then single reader —
// no locking needed, documented here so future callers know the contract.
JavaVM* g_net_vm = nullptr;
bool g_net_vm_probed = false;

// JNI_GetCreatedJavaVMs is a JNI-spec extension exported by the platform
// runtime; the NDK ships no stub library for it, so it is resolved via
// dlsym across the ART libraries an app process maps (libjavacore.so is
// the canonical home; the others are fallbacks for platform variation).
// Last-resort only: the restricted app linker namespace defeats it on
// API 37 (measured — identical finding to app/jni_battery.cpp). Returns
// true when a JavaVM was captured.
bool ProbeNetJavaVMViaRuntime() {
  using GetCreatedVMsFn = jint (*)(JavaVM**, jsize, jsize*);
  constexpr const char* kCandidates[] = {
      "libjavacore.so", "libopenjdk.so", "libandroid_runtime.so", "libart.so"};
  for (const char* lib : kCandidates) {
    void* handle = ::dlopen(lib, RTLD_NOW | RTLD_NOLOAD);
    if (handle == nullptr) handle = ::dlopen(lib, RTLD_LAZY);
    if (handle == nullptr) {
      __android_log_print(ANDROID_LOG_WARN, kLogTag,
                          "net jni: dlopen(%s) failed: %s", lib, ::dlerror());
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
                    get_vms(&g_net_vm, 1, &count) == JNI_OK &&
                    g_net_vm != nullptr;
    ::dlclose(handle); // refcount only; the runtime keeps it mapped
    if (ok) {
      __android_log_print(ANDROID_LOG_INFO, kLogTag,
                          "net jni: JavaVM captured via %s", lib);
      return true;
    }
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "net jni: %s has the symbol but no VM (rc=%d "
                        "count=%d)",
                        lib, probe_rc, count);
  }
  return false;
}

// android.net.TrafficStats handles + one-shot diagnostic flags. The two
// device-wide totals methods are required; the per-interface pair
// (getRxBytes/getTxBytes(String)) is API 31+ — a null method ID there is
// the EXPECTED "unsupported" state below 31, not an error.
struct NetJniHandles {
  bool initialized = false;
  bool logged_no_runtime = false;              // no JavaVM at all
  bool logged_totals_unusable = false;         // class/totals methods gone
  bool logged_per_iface_unsupported = false;   // API < 31 (or no methods)
  bool logged_names_unresolved = false;        // getifaddrs resolved nothing
  bool logged_summary = false;                 // one-shot first-sample dump
  jclass traffic_stats = nullptr;              // global ref (outlives frame)
  jmethodID get_total_rx = nullptr;            // getTotalRxBytes()J
  jmethodID get_total_tx = nullptr;            // getTotalTxBytes()J
  jmethodID get_rx_iface = nullptr;            // getRxBytes(String)J — API 31+
  jmethodID get_tx_iface = nullptr;            // getTxBytes(String)J — API 31+
};
NetJniHandles g_h;

// Set once InitNetHandles has proven the totals methods unusable — reads
// then degrade to nullopt/nullopt (no retry, no crash; SPEC §7).
bool g_totals_unusable = false;

// Resolve + cache the JNI handles. False (with the exception cleared) when
// the TrafficStats class or the totals methods are unavailable — the reads
// then degrade to all-unavailable (no retry). A missing per-interface
// method pair is NOT a failure: it is the honest API < 31 state, and the
// device-wide totals still work.
bool InitNetHandles(JNIEnv* env) {
  if (g_h.initialized) return !g_totals_unusable;
  g_h.initialized = true; // one-shot, even on failure

  jclass cls = env->FindClass("android/net/TrafficStats");
  if (cls == nullptr) {
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "net jni: android.net.TrafficStats class unavailable "
                        "— NET totals '-'");
    if (env->ExceptionCheck()) env->ExceptionClear();
    g_totals_unusable = true;
    return false;
  }
  g_h.traffic_stats = static_cast<jclass>(env->NewGlobalRef(cls));
  env->DeleteLocalRef(cls);

  g_h.get_total_rx = env->GetStaticMethodID(g_h.traffic_stats,
                                            "getTotalRxBytes", "()J");
  g_h.get_total_tx = env->GetStaticMethodID(g_h.traffic_stats,
                                            "getTotalTxBytes", "()J");
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (g_h.get_total_rx == nullptr || g_h.get_total_tx == nullptr) {
    __android_log_print(ANDROID_LOG_WARN, kLogTag,
                        "net jni: TrafficStats totals methods unavailable "
                        "— NET totals '-'");
    g_totals_unusable = true;
    return false;
  }

  // Per-interface reads (API 31+). GetStaticMethodID raises
  // NoSuchMethodError below 31 — clear it and carry on: the device-wide
  // totals are the primary source, per-iface rows are best-effort.
  g_h.get_rx_iface = env->GetStaticMethodID(g_h.traffic_stats, "getRxBytes",
                                            "(Ljava/lang/String;)J");
  g_h.get_tx_iface = env->GetStaticMethodID(g_h.traffic_stats, "getTxBytes",
                                            "(Ljava/lang/String;)J");
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (g_h.get_rx_iface == nullptr || g_h.get_tx_iface == nullptr) {
    g_h.get_rx_iface = nullptr;
    g_h.get_tx_iface = nullptr;
  }
  return true;
}

// Attach-or-get the env for this (sampler) thread; nullptr when no JavaVM
// is available at all. One-shot warning: without the handoff the NET tab
// degrades exactly like the pre-TrafficStats state (SPEC §7 — honest,
// never fabricated).
JNIEnv* AttachForRead() {
  if (g_net_vm == nullptr && !g_net_vm_probed) {
    g_net_vm_probed = true;
    ProbeNetJavaVMViaRuntime(); // logs its own outcome
  }
  if (g_net_vm == nullptr) {
    if (!g_h.logged_no_runtime) {
      g_h.logged_no_runtime = true;
      __android_log_print(
          ANDROID_LOG_WARN, kLogTag,
          "net jni: no JavaVM (app shell must hand ANativeActivity::vm to "
          "SetNetTrafficJavaVM) — NET '-'");
    }
    return nullptr;
  }
  JNIEnv* env = nullptr;
  if (g_net_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) !=
      JNI_OK) {
    if (g_net_vm->AttachCurrentThread(&env, nullptr) != JNI_OK ||
        env == nullptr) {
      __android_log_print(ANDROID_LOG_WARN, kLogTag,
                          "net jni: AttachCurrentThread failed — '-'");
      return nullptr;
    }
  }
  return env;
}

// One cumulative-counter read; nullopt on exception or a negative result
// (TrafficStats signals errors with -1 — never a real byte count, and a
// negative value must never reach the rate layer as a fabricated total).
std::optional<std::uint64_t> CallTotal(JNIEnv* env, jmethodID mid) {
  if (mid == nullptr) return std::nullopt;
  const jlong v = env->CallStaticLongMethod(g_h.traffic_stats, mid);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return std::nullopt;
  }
  if (v < 0) return std::nullopt;
  return static_cast<std::uint64_t>(v);
}

// Interface names via getifaddrs(), deduplicated (the list carries one
// entry per address family per interface) in enumeration order. Empty when
// enumeration fails or resolves nothing: under SELinux the netlink
// enumeration may not resolve (best-effort — SPEC §7: empty = no rows,
// never fabricated). Names are matched against TrafficStats per-iface
// totals by the caller; a name the platform cannot account for simply
// yields nullopt reads and no row.
std::vector<std::string> ListIfaceNames() {
  std::vector<std::string> names;
  struct ifaddrs* head = nullptr;
  if (::getifaddrs(&head) != 0 || head == nullptr) return names;
  for (const struct ifaddrs* ia = head; ia != nullptr; ia = ia->ifa_next) {
    if (ia->ifa_name == nullptr) continue;
    const std::string name{ia->ifa_name};
    bool seen = false;
    for (const std::string& n : names) {
      if (n == name) {
        seen = true;
        break;
      }
    }
    if (!seen) names.push_back(std::move(name));
  }
  ::freeifaddrs(head);
  return names;
}

} // namespace

NetTrafficTotals ReadNetTrafficTotals() {
  NetTrafficTotals out;
  JNIEnv* env = AttachForRead();
  if (env == nullptr || g_totals_unusable) return out;
  if (!InitNetHandles(env)) return out;

  out.rx_bytes = CallTotal(env, g_h.get_total_rx);
  out.tx_bytes = CallTotal(env, g_h.get_total_tx);

  // One-shot first-sample summary: probe evidence for issue #2. On-device
  // verification (the app shell's logcat) confirms the totals arrive; '-'
  // on either side means the platform refused and the rate layer degrades.
  if (!g_h.logged_summary && (out.rx_bytes || out.tx_bytes)) {
    g_h.logged_summary = true;
    __android_log_print(
        ANDROID_LOG_INFO, kLogTag,
        "net jni: totals since boot: rx=%s tx=%s bytes",
        out.rx_bytes ? std::to_string(*out.rx_bytes).c_str() : "-",
        out.tx_bytes ? std::to_string(*out.tx_bytes).c_str() : "-");
  }
  return out;
}

std::vector<NetIfaceTraffic> ReadNetIfaceTraffic() {
  std::vector<NetIfaceTraffic> out;
  JNIEnv* env = AttachForRead();
  if (env == nullptr || g_totals_unusable) return out;
  if (!InitNetHandles(env)) return out;

  // API < 31 (or a platform without the per-iface reads): honest empty
  // result — the NET tab then shows the device-wide aggregate only.
  if (g_h.get_rx_iface == nullptr || g_h.get_tx_iface == nullptr) {
    if (!g_h.logged_per_iface_unsupported) {
      g_h.logged_per_iface_unsupported = true;
      __android_log_print(
          ANDROID_LOG_INFO, kLogTag,
          "net jni: per-interface TrafficStats unavailable (API < 31?) — "
          "device-wide totals only");
    }
    return out;
  }

  const std::vector<std::string> names = ListIfaceNames();
  if (names.empty()) {
    if (!g_h.logged_names_unresolved) {
      g_h.logged_names_unresolved = true;
      __android_log_print(
          ANDROID_LOG_WARN, kLogTag,
          "net jni: getifaddrs resolved no interface names — "
          "per-interface rows unavailable (SELinux?)");
    }
    return out;
  }

  out.reserve(names.size());
  for (const std::string& name : names) {
    const jstring jname = env->NewStringUTF(name.c_str());
    if (jname == nullptr) continue; // local-ref pressure; skip, no crash
    NetIfaceTraffic t;
    t.name = name;
    const jlong rx =
        env->CallStaticLongMethod(g_h.traffic_stats, g_h.get_rx_iface, jname);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
    } else if (rx >= 0) {
      t.rx_bytes = static_cast<std::uint64_t>(rx);
    }
    const jlong tx =
        env->CallStaticLongMethod(g_h.traffic_stats, g_h.get_tx_iface, jname);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
    } else if (tx >= 0) {
      t.tx_bytes = static_cast<std::uint64_t>(tx);
    }
    env->DeleteLocalRef(jname);
    // Keep the entry even when one side failed (nullopt on that side — the
    // header contract). The rate layer decides what the frozen NetIfaceView
    // can represent: a row whose cumulative total is unknown is skipped
    // there rather than rendered with a fabricated 0.
    out.push_back(std::move(t));
  }
  return out;
}

void SetNetTrafficJavaVM(void* java_vm) {
  auto* vm = static_cast<JavaVM*>(java_vm);
  if (vm == nullptr) return;
  if (g_net_vm != vm) {
    g_net_vm = vm;
    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "net jni: JavaVM received (ANativeActivity::vm)");
  }
}

} // namespace om::app

#else // !defined(__ANDROID__) — host degradation (SPEC §7: never crash,
      // never fabricate; host tests link om_core + om_ui only and pull this
      // TU in textually — see tests/test_net_trafficstats.cpp).

namespace om::app {

NetTrafficTotals ReadNetTrafficTotals() { return {}; }

std::vector<NetIfaceTraffic> ReadNetIfaceTraffic() { return {}; }

void SetNetTrafficJavaVM(void* /*java_vm*/) {}

} // namespace om::app

#endif // defined(__ANDROID__)