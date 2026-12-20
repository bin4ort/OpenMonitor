// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Notification rules engine implementation. See core/notify_rules.h for the
// design contract (edge-triggered rules, cooldown, degradation, threading).

#include "core/notify_rules.h"

#include <cstdio>

namespace om::notify {
namespace {

// Format the human-readable, ASCII-only message for a fired event into `out`
// (which must have room for `out_size` bytes). snprintf NUL-terminates; the
// trailing write is belt-and-braces so the buffer is never left unterminated.
void FormatMessage(NotifyKind kind, const RuleInputs& inputs, double threshold,
                   double value, char* out, std::size_t out_size) {
  switch (kind) {
    case NotifyKind::kCpuLoadHigh:
      std::snprintf(out, out_size, "CPU load %.1f%% exceeded %.0f%% threshold",
                    value, threshold);
      break;
    case NotifyKind::kMemUsedHigh:
      std::snprintf(out, out_size, "Memory used %.1f%% exceeded %.0f%% threshold",
                    value, threshold);
      break;
    case NotifyKind::kTempHigh:
      std::snprintf(out, out_size, "Temperature %.1fC exceeded %.0fC threshold",
                    value, threshold);
      break;
    case NotifyKind::kBatteryLevelLow:
      std::snprintf(out, out_size, "Battery %.0f%% fell below %.0f%% threshold",
                    value, threshold);
      break;
    case NotifyKind::kChargingStarted:
      if (inputs.battery_level_percent.has_value()) {
        std::snprintf(out, out_size, "Charging started (%.0f%%)",
                      *inputs.battery_level_percent);
      } else {
        std::snprintf(out, out_size, "Charging started");
      }
      break;
    case NotifyKind::kChargingFull:
      std::snprintf(out, out_size, "Battery fully charged");
      break;
  }
  if (out_size > 0) {
    out[out_size - 1] = '\0';
  }
}

// Condition for a single rule given the current inputs. Sets *value to the
// measured reading that should be recorded on the event (for threshold rules
// that reading is the one that crossed; for charging rules it is the battery
// level, or 0.0 when unknown). Returns false when the reading is unavailable
// (degrade) or the threshold is not met.
bool EvaluateCondition(NotifyKind kind, const RuleInputs& inputs,
                       double threshold, double* value) {
  *value = 0.0;
  switch (kind) {
    case NotifyKind::kCpuLoadHigh:
      if (!inputs.cpu_load_percent.has_value()) return false;
      *value = *inputs.cpu_load_percent;
      return *value > threshold;
    case NotifyKind::kMemUsedHigh:
      if (!inputs.mem_used_percent.has_value()) return false;
      *value = *inputs.mem_used_percent;
      return *value > threshold;
    case NotifyKind::kTempHigh:
      if (!inputs.temp_celsius.has_value()) return false;
      *value = *inputs.temp_celsius;
      return *value > threshold;
    case NotifyKind::kBatteryLevelLow:
      if (!inputs.battery_level_percent.has_value()) return false;
      *value = *inputs.battery_level_percent;
      return *value < threshold;  // "below" threshold
    case NotifyKind::kChargingStarted:
      *value = inputs.battery_level_percent.value_or(0.0);
      return inputs.charging;
    case NotifyKind::kChargingFull:
      *value = inputs.battery_level_percent.value_or(0.0);
      return inputs.charging_full;
  }
  return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// NotifyEventQueue
// ---------------------------------------------------------------------------
void NotifyEventQueue::Push(const NotifyEvent& event) {
  std::lock_guard<std::mutex> lock(mutex_);
  const std::size_t next = (tail_ + count_) % kCapacity;
  events_[next] = event;
  if (count_ < kCapacity) {
    ++count_;
  } else {
    // Full: the slot we just wrote is the oldest, advance the tail to drop it.
    tail_ = (tail_ + 1) % kCapacity;
  }
}

void NotifyEventQueue::Clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  count_ = 0;
  tail_ = 0;
}

std::size_t NotifyEventQueue::size() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return count_;
}

bool NotifyEventQueue::empty() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return count_ == 0;
}

// ---------------------------------------------------------------------------
// NotifyRulesEngine
// ---------------------------------------------------------------------------
void NotifyRulesEngine::SetEnabled(NotifyKind kind, bool enabled) {
  states_[static_cast<std::size_t>(kind)].config.enabled = enabled;
}

void NotifyRulesEngine::SetThreshold(NotifyKind kind, double threshold) {
  states_[static_cast<std::size_t>(kind)].config.threshold = threshold;
}

void NotifyRulesEngine::SetCooldownMs(NotifyKind kind, std::uint64_t cooldown_ms) {
  states_[static_cast<std::size_t>(kind)].config.cooldown_ms = cooldown_ms;
}

void NotifyRulesEngine::SetSink(NotificationSink* sink) { sink_ = sink; }

std::size_t NotifyRulesEngine::EvaluateRules(const RuleInputs& inputs,
                                             std::uint64_t now_ms) {
  std::size_t fired = 0;
  for (std::size_t k = 0; k < kNotifyKindCount; ++k) {
    const NotifyKind kind = static_cast<NotifyKind>(k);
    RuleState& st = states_[k];

    // Disabled rules are skipped entirely: their edge state is frozen, so
    // enabling a rule later starts from a clean "not armed" baseline.
    if (!st.config.enabled) {
      continue;
    }

    double value = 0.0;
    const bool condition = EvaluateCondition(kind, inputs, st.config.threshold,
                                             &value);
    const bool rising = condition && !st.active;
    const bool falling = !condition && st.active;

    if (rising) {
      st.active = true;
      const bool never_fired = (st.last_fire_ms < 0);
      const bool cooldown_elapsed =
          never_fired ||
          (now_ms >= static_cast<std::uint64_t>(st.last_fire_ms) &&
           now_ms - static_cast<std::uint64_t>(st.last_fire_ms) >=
               st.config.cooldown_ms);
      if (cooldown_elapsed) {
        NotifyEvent ev;
        ev.timestamp_ms = now_ms;
        ev.kind = kind;
        ev.value = value;
        FormatMessage(kind, inputs, st.config.threshold, value, ev.message,
                      sizeof(ev.message));
        queue_.Push(ev);
        if (sink_ != nullptr) {
          sink_->OnNotification(ev);
        }
        st.last_fire_ms = static_cast<std::int64_t>(now_ms);
        ++fired;
      }
      // else: suppressed by cooldown. The rule stays armed (active) so it will
      // not re-fire until the condition clears and rises again.
    } else if (falling) {
      st.active = false;
    }
  }
  return fired;
}

void NotifyRulesEngine::ResetState() {
  for (RuleState& st : states_) {
    st.active = false;
    st.last_fire_ms = -1;
  }
}

}  // namespace om::notify