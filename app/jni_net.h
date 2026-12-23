// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// NET TrafficStats escape hatch (issue #2) — the documented fallback for
// when the pure-native NET paths are insufficient (SPEC §4.1: "C-side JNI
// calls only ... only after a pure-native workaround is documented as
// insufficient"; SPEC §7 data sources).
//
// WHY THIS EXISTS (measured, not assumed — API 37 emulator, untrusted_app
// context): /proc/net/dev, /sys/class/net AND netlink RTM_GETLINK are all
// SELinux-denied for unprivileged apps (hard neverallow on
// netlink_route_socket; proc_net/proc_net_tcp_udp denials — see the NETPROBE
// evidence in app/native_entry.cpp and AGENTS.md platform facts). That is
// why the NET tab used to render empty on real devices: read_net_dev and
// read_net_tcp_established can never produce data there. No app-level
// permission can fix it.
//
// WHAT THIS PROVIDES: android.net.TrafficStats via pure C-side JNI (no Java
// sources — SPEC §4.1, AGENTS.md standing rule 2):
//   * Device-wide rx/tx totals (getTotalRxBytes/getTotalTxBytes) — bytes
//     since boot, NO permission needed, works on all API levels. The rate
//     layer (CoreDataSource::MapNetTrafficStats) turns consecutive totals
//     into B/s via deltas, mirroring how the procfs rates are computed
//     (om::counter_rate — the same primitive NetDeltaEngine uses).
//   * Per-interface totals (getRxBytes/getTxBytes(iface), API 31+) with
//     names from getifaddrs() — BEST-EFFORT under SELinux (the netlink
//     enumeration may not resolve); an empty result simply means no
//     per-interface rows, never a crash and never fabricated data.
//
// HOST-SAFETY (hard requirement, same rule as app/notification_delivery.h):
// this header MUST stay compilable on the host (no <jni.h>, no Android
// headers) — host tests link om_core + om_ui only and never link app/.
// Concretely:
//   * SetNetTrafficJavaVM takes an opaque void* (the .cpp casts it to
//     JavaVM*), keeping <jni.h> out of this header entirely.
//   * The delta math below is pure, platform-independent inline code — host
//     tests exercise the exact rate semantics the Android path uses.
//   * The JNI entry points degrade to "unavailable" on the host (nullopt /
//     empty — SPEC §7), so host tests and builds stay green; the real JNI
//     implementation lives in app/jni_net.cpp behind __ANDROID__ and is
//     verified on-device.
//
// ASSEMBLY (the app shell wires this in — NOT done in this workstream):
//   Inside Init(android_app* app), alongside om::app::InitBattery:
//     om::app::SetNetTrafficJavaVM(app->activity->vm);  // ANativeActivity::vm
//   ANativeActivity::vm is the sanctioned JNI route on NativeActivity: the
//   library load is a native dlopen, so JNI_OnLoad is never invoked (measured
//   on API 37 — see app/jni_battery.cpp). JNI_OnLoad is already defined in
//   app/jni_battery.cpp; a second definition in this library would be a
//   duplicate symbol, so this translation unit deliberately does NOT define
//   one. Without the handoff the bridge stays lazy: reads report
//   unavailable (the NET tab then degrades exactly as before — honest,
//   SPEC §7) and a one-shot warning is logged.
//
// Threading: the readers run on the sampler thread (CoreDataSource::MapNet);
// the JavaVM is cached from SetNetTrafficJavaVM (or the dlsym probe, a
// last-resort fallback measured defeated by the app linker namespace) and
// the calling thread is attached via GetEnv/AttachCurrentThread — the same
// convention as app/jni_battery.cpp.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/om_core.hpp"  // om::counter_rate — the shared delta primitive

namespace om::app {

// ---------------------------------------------------------------------------
// Data shapes (plain structs — no JNI types leak into this header).
// ---------------------------------------------------------------------------

// One traffic sample: cumulative bytes since boot. nullopt per side =
// unavailable (never fabricated — SPEC §7). Device-wide totals cover every
// interface (including loopback); per-interface samples are the API 31+
// best-effort path.
struct NetTrafficTotals {
  std::optional<std::uint64_t> rx_bytes;
  std::optional<std::uint64_t> tx_bytes;
};

// Per-interface totals, matched by name across ticks (same convention as
// NetDeltaEngine's name matching).
struct NetIfaceTraffic {
  std::string name;
  std::optional<std::uint64_t> rx_bytes;
  std::optional<std::uint64_t> tx_bytes;
};

// Rates between two samples (bytes/s per side). nullopt = unavailable.
struct NetTrafficRates {
  std::optional<double> rx_bytes_per_s;
  std::optional<double> tx_bytes_per_s;
};

struct NetIfaceTrafficRates {
  std::string name;
  std::optional<double> rx_bytes_per_s;
  std::optional<double> tx_bytes_per_s;
};

// ---------------------------------------------------------------------------
// Pure delta math (platform-independent, host-testable).
//
// Mirrors om::counter_rate semantics exactly: a side is unavailable when the
// baseline or the current sample lacks it, when elapsed <= 0 (also catches
// NaN), or when the counter reset (cur < prev). Nothing is ever fabricated
// (SPEC §7) — the UI renders nullopt as "-".
// ---------------------------------------------------------------------------

// Device-wide rates between a baseline sample (nullopt on the first tick)
// and the current one.
[[nodiscard]] inline NetTrafficRates NetTrafficRateBetween(
    const std::optional<NetTrafficTotals>& prev,
    const NetTrafficTotals& cur,
    double elapsed_s) noexcept {
  NetTrafficRates out;
  if (prev) {
    if (prev->rx_bytes && cur.rx_bytes) {
      out.rx_bytes_per_s =
          om::counter_rate(*prev->rx_bytes, *cur.rx_bytes, elapsed_s);
    }
    if (prev->tx_bytes && cur.tx_bytes) {
      out.tx_bytes_per_s =
          om::counter_rate(*prev->tx_bytes, *cur.tx_bytes, elapsed_s);
    }
  }
  return out;
}

// Per-interface rates, matched by name: a baseline for a different (or no)
// name yields unavailable rates, exactly like an interface that appeared or
// reappeared between samples.
[[nodiscard]] inline NetIfaceTrafficRates NetIfaceTrafficRateBetween(
    const std::optional<NetIfaceTraffic>& prev,
    const NetIfaceTraffic& cur,
    double elapsed_s) noexcept {
  NetIfaceTrafficRates out;
  out.name = cur.name;
  if (prev && prev->name == cur.name) {
    if (prev->rx_bytes && cur.rx_bytes) {
      out.rx_bytes_per_s =
          om::counter_rate(*prev->rx_bytes, *cur.rx_bytes, elapsed_s);
    }
    if (prev->tx_bytes && cur.tx_bytes) {
      out.tx_bytes_per_s =
          om::counter_rate(*prev->tx_bytes, *cur.tx_bytes, elapsed_s);
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// JNI entry points (Android) / host degradation.
// ---------------------------------------------------------------------------

// Device-wide rx/tx totals via android.net.TrafficStats
// (getTotalRxBytes/getTotalTxBytes — no permission needed, all API levels).
// Android: JNI, lazy (handles resolve on the first call). Host build:
// always unavailable (nullopt/nullopt) — never crashes, so host tests and
// builds stay green (SPEC §7).
NetTrafficTotals ReadNetTrafficTotals();

// Per-interface totals via TrafficStats.getRxBytes/getTxBytes(iface)
// (API 31+), with names from getifaddrs(). Best-effort under SELinux: the
// vector is empty when the names do not resolve, when the API predates 31,
// or on the host build. Entries whose reads failed carry nullopt on that
// side; a side that succeeded keeps its real cumulative value.
std::vector<NetIfaceTraffic> ReadNetIfaceTraffic();

// Hands the process JavaVM to the bridge. The app shell calls this with
// ANativeActivity::vm at init (the sanctioned pure-native route on
// NativeActivity — see the assembly note above). Opaque void* keeps <jni.h>
// out of this header (host-safety rule). Null-safe and idempotent; a later
// non-null vm wins (single VM per process). Deliberately NOT named
// SetJavaVM: that symbol is already taken by app/jni_battery.h, and a
// same-name/same-signature function in this library would be a duplicate
// symbol at link time (same rule as SetNotificationJavaVM).
void SetNetTrafficJavaVM(void* java_vm);

}  // namespace om::app