// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Notification rules engine — host tests (issue #21). Pure-C++ coverage of
// core/notify_rules.{h,cpp}: defaults, edge-triggered fire/re-arm semantics,
// cooldown suppression, below-threshold battery logic, boolean charging
// edges, disabled-rule freezing, degradation on missing readings, the
// bounded newest-first queue, and the engine -> RecordingNotificationSink
// pipeline (the inline fake from app/notification_delivery.h — host-safe by
// design; the JNI sink is never instantiated here).

#include <doctest/doctest.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "app/notification_delivery.h"
#include "core/notify_rules.h"

namespace {

using namespace om::notify;

RuleInputs CpuOnly(double load) {
  RuleInputs in;
  in.cpu_load_percent = load;
  return in;
}

RuleInputs EmptyInputs() { return RuleInputs{}; }

} // namespace

TEST_SUITE("notification rules (headless)") {

TEST_CASE("defaults: rules ship disabled with per-kind thresholds") {
  NotifyRulesEngine engine;
  for (std::size_t k = 0; k < kNotifyKindCount; ++k) {
    const NotifyKind kind = static_cast<NotifyKind>(k);
    CHECK_FALSE(engine.IsEnabled(kind));
    CHECK(engine.config(kind).threshold == DefaultThreshold(kind));
    CHECK(engine.config(kind).cooldown_ms == kDefaultCooldownMs);
  }
  CHECK(NotifyKindName(NotifyKind::kCpuLoadHigh) == std::string("cpu_load_high"));
  CHECK(NotifyKindName(NotifyKind::kChargingFull) == std::string("charging_full"));
}

TEST_CASE("cpu high: edge-triggered fire, no spam, re-arm on clear") {
  NotifyRulesEngine engine;
  engine.SetEnabled(NotifyKind::kCpuLoadHigh, true);
  engine.SetThreshold(NotifyKind::kCpuLoadHigh, 90.0);
  engine.SetCooldownMs(NotifyKind::kCpuLoadHigh, 0);

  CHECK(engine.EvaluateRules(CpuOnly(95.0), 0) == 1);   // rising edge fires
  CHECK(engine.EvaluateRules(CpuOnly(96.0), 1000) == 0); // still above: silent
  CHECK(engine.IsActive(NotifyKind::kCpuLoadHigh));
  CHECK(engine.EvaluateRules(CpuOnly(50.0), 2000) == 0); // falling: re-arms
  CHECK_FALSE(engine.IsActive(NotifyKind::kCpuLoadHigh));
  CHECK(engine.EvaluateRules(CpuOnly(95.0), 3000) == 1); // rising again fires
  CHECK(engine.events().size() == 2);
}

TEST_CASE("cooldown suppresses rapid re-fire, then allows it") {
  NotifyRulesEngine engine;
  engine.SetEnabled(NotifyKind::kCpuLoadHigh, true);
  engine.SetThreshold(NotifyKind::kCpuLoadHigh, 90.0);
  engine.SetCooldownMs(NotifyKind::kCpuLoadHigh, 1000);

  CHECK(engine.EvaluateRules(CpuOnly(95.0), 0) == 1);     // fires at t=0
  CHECK(engine.EvaluateRules(CpuOnly(50.0), 500) == 0);   // re-arm
  CHECK(engine.EvaluateRules(CpuOnly(95.0), 600) == 0);   // suppressed (<1s)
  CHECK(engine.events().size() == 1);
  CHECK(engine.IsActive(NotifyKind::kCpuLoadHigh));       // stays armed
  CHECK(engine.EvaluateRules(CpuOnly(95.0), 1500) == 0);  // still armed: silent
  CHECK(engine.EvaluateRules(CpuOnly(50.0), 1600) == 0);  // re-arm
  CHECK(engine.EvaluateRules(CpuOnly(95.0), 1700) == 1);  // cooldown elapsed
  CHECK(engine.events().size() == 2);
}

TEST_CASE("battery low: below-threshold semantics; unavailable never fires") {
  NotifyRulesEngine engine;
  engine.SetEnabled(NotifyKind::kBatteryLevelLow, true);
  engine.SetThreshold(NotifyKind::kBatteryLevelLow, 15.0);
  engine.SetCooldownMs(NotifyKind::kBatteryLevelLow, 0);

  RuleInputs low;
  low.battery_level_percent = 10.0;
  CHECK(engine.EvaluateRules(low, 0) == 1); // 10 < 15 fires
  RuleInputs high;
  high.battery_level_percent = 20.0;
  CHECK(engine.EvaluateRules(high, 1000) == 0); // 20 >= 15: re-arms, silent
  CHECK_FALSE(engine.IsActive(NotifyKind::kBatteryLevelLow));

  // Unavailable readings degrade: the rule can never fire on absent data.
  NotifyRulesEngine fresh;
  fresh.SetEnabled(NotifyKind::kBatteryLevelLow, true);
  fresh.SetCooldownMs(NotifyKind::kBatteryLevelLow, 0);
  for (std::uint64_t t = 0; t < 3000; t += 1000) {
    CHECK(fresh.EvaluateRules(EmptyInputs(), t) == 0);
  }
}

TEST_CASE("charging rules are boolean edges") {
  NotifyRulesEngine engine;
  engine.SetEnabled(NotifyKind::kChargingStarted, true);
  engine.SetEnabled(NotifyKind::kChargingFull, true);
  engine.SetCooldownMs(NotifyKind::kChargingStarted, 0);
  engine.SetCooldownMs(NotifyKind::kChargingFull, 0);

  RuleInputs charging;
  charging.charging = true;
  charging.battery_level_percent = 42.0;
  CHECK(engine.EvaluateRules(charging, 0) == 1); // started fires once
  CHECK(engine.EvaluateRules(charging, 1000) == 0);

  RuleInputs full = charging;
  full.charging_full = true;
  CHECK(engine.EvaluateRules(full, 2000) == 1); // full fires once
  CHECK(engine.EvaluateRules(full, 3000) == 0);

  RuleInputs idle;
  CHECK(engine.EvaluateRules(idle, 4000) == 0); // both re-arm
  CHECK(engine.EvaluateRules(charging, 5000) == 1); // started re-fires
}

TEST_CASE("disabled rules stay frozen; enabling starts from a clean baseline") {
  NotifyRulesEngine engine;
  engine.SetThreshold(NotifyKind::kCpuLoadHigh, 90.0);
  engine.SetCooldownMs(NotifyKind::kCpuLoadHigh, 0);
  // Disabled: high load must not fire.
  for (std::uint64_t t = 0; t < 3000; t += 1000) {
    CHECK(engine.EvaluateRules(CpuOnly(99.0), t) == 0);
  }
  CHECK_FALSE(engine.IsActive(NotifyKind::kCpuLoadHigh));
  // Enable: the next high sample is a rising edge from the frozen baseline.
  engine.SetEnabled(NotifyKind::kCpuLoadHigh, true);
  CHECK(engine.EvaluateRules(CpuOnly(99.0), 4000) == 1);
}

TEST_CASE("missing readings degrade across all sensor rules") {
  NotifyRulesEngine engine;
  for (std::size_t k = 0; k < kNotifyKindCount; ++k) {
    engine.SetEnabled(static_cast<NotifyKind>(k), true);
    engine.SetCooldownMs(static_cast<NotifyKind>(k), 0);
  }
  // All readings unavailable, charging flags false: nothing may fire, ever.
  for (std::uint64_t t = 0; t < 5000; t += 1000) {
    CHECK(engine.EvaluateRules(EmptyInputs(), t) == 0);
  }
  CHECK(engine.events().empty());
}

TEST_CASE("queue: bounded at 100, newest-first, drops oldest") {
  NotifyEventQueue q;
  for (int i = 0; i < 150; ++i) {
    NotifyEvent ev;
    ev.timestamp_ms = static_cast<std::uint64_t>(i);
    ev.value = static_cast<double>(i);
    std::snprintf(ev.message, sizeof(ev.message), "event %d", i);
    q.Push(ev);
  }
  CHECK(q.size() == NotifyEventQueue::kCapacity);
  int seen = 0;
  std::uint64_t first = 0;
  std::uint64_t last = 0;
  q.ForEachNewestFirst([&](const NotifyEvent& ev) {
    if (seen == 0) first = ev.timestamp_ms;
    last = ev.timestamp_ms;
    ++seen;
  });
  CHECK(seen == static_cast<int>(NotifyEventQueue::kCapacity));
  CHECK(first == 149); // newest first
  CHECK(last == 50);   // oldest of the surviving 100 (0..49 dropped)
}

TEST_CASE("sink pipeline: events delivered verbatim, messages ASCII + kind-specific") {
  om::app::RecordingNotificationSink rec;
  NotifyRulesEngine engine;
  engine.SetSink(&rec);
  engine.SetEnabled(NotifyKind::kCpuLoadHigh, true);
  engine.SetThreshold(NotifyKind::kCpuLoadHigh, 90.0);
  engine.SetCooldownMs(NotifyKind::kCpuLoadHigh, 0);

  CHECK(engine.EvaluateRules(CpuOnly(95.0), 0) == 1);
  REQUIRE(rec.count() == 1);
  const NotifyEvent& ev = rec.events()[0];
  CHECK(ev.kind == NotifyKind::kCpuLoadHigh);
  CHECK(ev.value == 95.0);
  CHECK(std::strstr(ev.message, "CPU load") != nullptr);
  for (std::size_t i = 0; i < kNotifyMessageMax; ++i) {
    const char c = ev.message[i];
    if (c == '\0') break;
    CHECK(static_cast<unsigned char>(c) < 128); // ASCII-only (JNI-safe)
  }

  // Temperature + battery messages are kind-specific too.
  engine.SetEnabled(NotifyKind::kTempHigh, true);
  engine.SetCooldownMs(NotifyKind::kTempHigh, 0);
  RuleInputs hot;
  hot.temp_celsius = 75.0;
  CHECK(engine.EvaluateRules(hot, 1000) == 1);
  CHECK(std::strstr(rec.events()[1].message, "Temperature") != nullptr);

  engine.SetEnabled(NotifyKind::kBatteryLevelLow, true);
  engine.SetCooldownMs(NotifyKind::kBatteryLevelLow, 0);
  RuleInputs low;
  low.battery_level_percent = 5.0;
  CHECK(engine.EvaluateRules(low, 2000) == 1);
  CHECK(std::strstr(rec.events()[2].message, "Battery") != nullptr);
  CHECK(rec.count() == 3);
}

TEST_CASE("ResetState re-arms immediately (keeps configuration)") {
  NotifyRulesEngine engine;
  engine.SetEnabled(NotifyKind::kCpuLoadHigh, true);
  engine.SetThreshold(NotifyKind::kCpuLoadHigh, 90.0);
  engine.SetCooldownMs(NotifyKind::kCpuLoadHigh, 0);
  CHECK(engine.EvaluateRules(CpuOnly(95.0), 0) == 1);
  engine.ResetState();
  CHECK_FALSE(engine.IsActive(NotifyKind::kCpuLoadHigh));
  CHECK(engine.config(NotifyKind::kCpuLoadHigh).threshold == 90.0); // kept
  CHECK(engine.EvaluateRules(CpuOnly(95.0), 1000) == 1); // re-fires at once
  CHECK(engine.events().size() == 2);
}

} // TEST_SUITE("notification rules (headless)")