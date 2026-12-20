// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// OpenMonitor notification rules engine — pure C++20, zero Android deps.
//
// The engine evaluates a fixed set of alert rules against a snapshot of
// system readings and emits NotifyEvent records when a rule *crosses* its
// threshold (rising edge), honouring a per-rule cooldown window. It is the
// pure-model half of the notification feature: it knows nothing about JNI,
// Android, or ImGui. The app layer (app/notification_delivery.*) supplies a
// NotificationSink that fans events out to the Android notification system; the
// in-app overlay renders the same events from the bounded queue.
//
// Design notes
// ------------
// * Edge-triggered, level-cleared rules. A rule fires once when its condition
//   transitions false -> true ("rising edge"), stays silent while the condition
//   remains true (no spam), and re-arms when the condition returns to false
//   ("falling edge"). A cooldown window (default 60 s) additionally suppresses
//   a re-fire that happens too soon after the previous one.
// * Degradation, not crashing (SPEC §7). Every reading is std::optional; a
//   missing reading makes the condition false, so a rule can never fire on
//   absent data (e.g. temperature is thermal-zone readable on some devices
//   and SELinux-denied on others — the rule simply stays quiet).
// * All messages are fixed-buffer, ASCII-only (JNI-safe), formatted with
//   snprintf. No allocation happens anywhere on the evaluation path.
// * The event queue is bounded (ring buffer, newest-first, drops oldest) and
//   mutex-protected so the sampler thread can push while the UI thread reads.
//
// Threading contract
// ------------------
// NotifyRulesEngine itself is NOT internally synchronised: EvaluateRules and
// all Set*/config accessors must be called from a single thread (the sampler
// tick). Only the embedded NotifyEventQueue is thread-safe (mutex), so the UI
// may read events() concurrently with evaluation. The parent owns this
// discipline; the engine never spawns threads or locks the rule state.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>

namespace om::notify {

// ---------------------------------------------------------------------------
// Rule kinds
// ---------------------------------------------------------------------------
// The feature request asked for "different kinds of notifications"; the four
// sensor families map onto six concrete rules because the battery family
// splits into three distinct triggers (level low, charging started, charging
// full). See the mapping table in the implementation report.
enum class NotifyKind : std::uint8_t {
  kCpuLoadHigh = 0,      // total CPU load above threshold (%)
  kMemUsedHigh,          // memory used above threshold (%)
  kTempHigh,             // temperature above threshold (°C)
  kBatteryLevelLow,      // battery level below threshold (%)
  kChargingStarted,      // rising edge: charger connected / charging began
  kChargingFull,         // rising edge: battery reported fully charged
};

inline constexpr std::size_t kNotifyKindCount = 6;

// Stable, snake_case identifiers — used for logging, future persistence and
// the in-app center. Never localised.
[[nodiscard]] constexpr const char* NotifyKindName(NotifyKind kind) noexcept {
  switch (kind) {
    case NotifyKind::kCpuLoadHigh:     return "cpu_load_high";
    case NotifyKind::kMemUsedHigh:     return "mem_used_high";
    case NotifyKind::kTempHigh:        return "temp_high";
    case NotifyKind::kBatteryLevelLow: return "battery_level_low";
    case NotifyKind::kChargingStarted: return "charging_started";
    case NotifyKind::kChargingFull:    return "charging_full";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------
// Fixed 128-byte message buffer: ASCII-only so it crosses the JNI boundary as
// a plain UTF-8 jstring without encoding surprises, and large enough for the
// longest formatted message with generous headroom.
inline constexpr std::size_t kNotifyMessageMax = 128;

struct NotifyEvent {
  std::uint64_t timestamp_ms = 0;          // monotonic ms at fire time
  NotifyKind kind = NotifyKind::kCpuLoadHigh;
  double value = 0.0;                      // measured reading that triggered
  char message[kNotifyMessageMax] = {};    // NUL-terminated, ASCII-only
};

// ---------------------------------------------------------------------------
// Rule configuration
// ---------------------------------------------------------------------------
inline constexpr std::uint64_t kDefaultCooldownMs = 60000;  // 60 s

// Per-kind default thresholds. Charging rules are edge-triggered on a boolean
// and ignore the threshold (0.0 here).
[[nodiscard]] constexpr double DefaultThreshold(NotifyKind kind) noexcept {
  switch (kind) {
    case NotifyKind::kCpuLoadHigh:     return 90.0;
    case NotifyKind::kMemUsedHigh:     return 90.0;
    case NotifyKind::kTempHigh:        return 60.0;
    case NotifyKind::kBatteryLevelLow: return 15.0;
    case NotifyKind::kChargingStarted:
    case NotifyKind::kChargingFull:    return 0.0;  // unused
  }
  return 0.0;
}

struct RuleConfig {
  bool enabled = false;                 // rules ship OFF; the user opts in
  double threshold = 0.0;               // engine seeds per-kind defaults
  std::uint64_t cooldown_ms = kDefaultCooldownMs;
};

// ---------------------------------------------------------------------------
// Inputs
// ---------------------------------------------------------------------------
// One snapshot of readings fed to EvaluateRules. std::nullopt means "this
// reading is unavailable" (degrade, never fire). The parent maps om::Published
// onto this struct at the assembly hook (see report); it is deliberately a
// plain value type so tests can build inputs trivially.
struct RuleInputs {
  std::optional<double> cpu_load_percent;      // total CPU load %
  std::optional<double> mem_used_percent;      // memory used %
  std::optional<double> temp_celsius;          // nullopt = thermal unreadable
  std::optional<double> battery_level_percent; // battery level %
  bool charging = false;                       // charging in progress
  bool charging_full = false;                  // reported fully charged
};

// ---------------------------------------------------------------------------
// Delivery sink
// ---------------------------------------------------------------------------
// Implemented by the app layer (JNI sink) and by the host-test recording fake.
// OnNotification is invoked synchronously on the evaluating thread immediately
// after the event is pushed to the queue. It must not throw and must not block
// for long; a null sink is allowed (queue-only mode).
class NotificationSink {
public:
  virtual ~NotificationSink() = default;
  virtual void OnNotification(const NotifyEvent& event) = 0;
};

// ---------------------------------------------------------------------------
// Bounded event queue (newest-first, drops oldest)
// ---------------------------------------------------------------------------
// Ring buffer of kCapacity events. Push overwrites the oldest entry when full.
// Thread-safe: the sampler thread pushes while the UI thread iterates.
class NotifyEventQueue {
public:
  static constexpr std::size_t kCapacity = 100;

  NotifyEventQueue() = default;
  NotifyEventQueue(const NotifyEventQueue&) = delete;
  NotifyEventQueue& operator=(const NotifyEventQueue&) = delete;

  void Push(const NotifyEvent& event);   // thread-safe; drops oldest when full
  void Clear();                          // thread-safe

  [[nodiscard]] std::size_t size() const;   // number of live events (<= cap)
  [[nodiscard]] bool empty() const;

  // Iterate newest-first under a single lock (atomic snapshot). fn receives
  // const NotifyEvent&. Allocation-free.
  template <typename Fn>
  void ForEachNewestFirst(Fn&& fn) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t i = 0; i < count_; ++i) {
      fn(events_[PhysicalIndex(i)]);
    }
  }

private:
  // Logical newest-first index -> physical ring slot.
  [[nodiscard]] std::size_t PhysicalIndex(std::size_t newest_first) const {
    return (tail_ + count_ - 1 - newest_first) % kCapacity;
  }

  mutable std::mutex mutex_;
  std::array<NotifyEvent, kCapacity> events_{};
  std::size_t count_ = 0;   // live entries (<= kCapacity)
  std::size_t tail_ = 0;    // physical slot of the oldest live entry
};

// ---------------------------------------------------------------------------
// Rules engine
// ---------------------------------------------------------------------------
class NotifyRulesEngine {
public:
  struct RuleState {
    RuleConfig config;
    bool active = false;            // condition currently true (armed)
    std::int64_t last_fire_ms = -1; // monotonic ms of last fire; -1 = never
  };

  NotifyRulesEngine() {
    for (std::size_t k = 0; k < kNotifyKindCount; ++k) {
      const NotifyKind kind = static_cast<NotifyKind>(k);
      states_[k].config.threshold = DefaultThreshold(kind);
      states_[k].config.cooldown_ms = kDefaultCooldownMs;
      // enabled remains false: rules ship off.
    }
  }

  NotifyRulesEngine(const NotifyRulesEngine&) = delete;
  NotifyRulesEngine& operator=(const NotifyRulesEngine&) = delete;

  // --- configuration (single thread; do not race with EvaluateRules) -------
  void SetEnabled(NotifyKind kind, bool enabled);
  void SetThreshold(NotifyKind kind, double threshold);
  void SetCooldownMs(NotifyKind kind, std::uint64_t cooldown_ms);
  [[nodiscard]] const RuleConfig& config(NotifyKind kind) const {
    return states_[static_cast<std::size_t>(kind)].config;
  }
  [[nodiscard]] bool IsEnabled(NotifyKind kind) const {
    return states_[static_cast<std::size_t>(kind)].config.enabled;
  }
  // True while the rule's condition is currently satisfied (rising edge seen,
  // not yet cleared). Single-thread readers only (see threading contract).
  [[nodiscard]] bool IsActive(NotifyKind kind) const {
    return states_[static_cast<std::size_t>(kind)].active;
  }

  // --- delivery ------------------------------------------------------------
  void SetSink(NotificationSink* sink);  // non-owning; may be null (queue-only)
  [[nodiscard]] NotificationSink* sink() const { return sink_; }

  // --- evaluation ----------------------------------------------------------
  // Evaluate every enabled rule against `inputs` at monotonic time `now_ms`.
  // Returns the number of events fired this tick. Fired events are pushed to
  // events() and (if a sink is set) delivered synchronously.
  std::size_t EvaluateRules(const RuleInputs& inputs, std::uint64_t now_ms);

  [[nodiscard]] const NotifyEventQueue& events() const { return queue_; }
  void ClearEvents() { queue_.Clear(); }

  // Reset edge-detection state for all rules (keeps configuration). Lets a
  // rule re-fire on its next rising edge regardless of prior cooldown.
  void ResetState();

private:
  RuleState states_[kNotifyKindCount]{};
  NotificationSink* sink_ = nullptr;
  NotifyEventQueue queue_;
};

}  // namespace om::notify