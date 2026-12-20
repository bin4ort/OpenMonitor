// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_battery.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "imgui.h"

namespace om::ui {

namespace {

// Process-lifetime registry (magic static: no static-init-order hazards;
// registration happens at library load, reads on the render thread).
std::shared_ptr<om::BatterySource>& Registry() {
  static std::shared_ptr<om::BatterySource> s_source;
  return s_source;
}

// Detail row: dim label padded to 10 columns + value (same pattern as the
// MEM tab). Empty/unavailable values render as "-" (SPEC §7).
void DetailRow(std::string_view label, std::string_view value,
               const ThemeColors& colors) {
  std::string padded(label);
  while (padded.size() < 10) padded += ' ';
  ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
  ImGui::TextUnformatted(padded.c_str(), padded.c_str() + padded.size());
  ImGui::PopStyleColor();
  ImGui::SameLine();
  if (value.empty()) value = "-";
  ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
  ImGui::TextUnformatted(value.data(), value.data() + value.size());
  ImGui::PopStyleColor();
}

// --- formatters (ASCII only — project rule: no emoji/Unicode symbols) ------

std::string FormatCurrent(std::int64_t micro_amps) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.1f mA",
                static_cast<double>(micro_amps) / 1000.0);
  return std::string(buf);
}

std::string FormatVoltage(std::int64_t micro_volts) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.2f V",
                static_cast<double>(micro_volts) / 1.0e6);
  return std::string(buf);
}

std::string FormatPower(double milli_watts) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.0f mW", milli_watts);
  return std::string(buf);
}

// Hours -> "1.7 h" / "45 min" (sub-hour precision stays in minutes).
std::string FormatHours(double hours) {
  char buf[32];
  if (hours >= 1.0) {
    std::snprintf(buf, sizeof(buf), "%.1f h", hours);
  } else {
    std::snprintf(buf, sizeof(buf), "%.0f min", hours * 60.0);
  }
  return std::string(buf);
}

std::string FormatTemp(float celsius) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.1f C", static_cast<double>(celsius));
  return std::string(buf);
}

const char* OnlineState(bool online) { return online ? "online" : "offline"; }

} // namespace

void SetBatterySource(std::shared_ptr<om::BatterySource> source) {
  Registry() = std::move(source);
}

const om::BatterySource* ActiveBatterySource() { return Registry().get(); }

void DrawBatteryTab(const om::BatterySource& source, const ThemeColors& colors) {
  const om::BatterySample sample = source.Read(); // one pull per frame

  // Headline band: level % (large) + charging-state text (SPEC §6 top band).
  ImGui::PushStyleColor(ImGuiCol_Text, colors.text_bright);
  ImGui::PushFont(nullptr, kBaseFontSize * 2.2f);
  if (sample.level_percent.has_value()) {
    ImGui::Text("%d%%", *sample.level_percent);
  } else {
    ImGui::TextUnformatted("-"); // SPEC §7: unavailable -> "-"
  }
  ImGui::PopFont();
  ImGui::PopStyleColor();

  const char* status_name =
      sample.status.has_value() ? om::BatteryStatusName(*sample.status) : "";
  ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
  ImGui::TextUnformatted(*status_name != '\0' ? status_name : "-");
  ImGui::PopStyleColor();

  // Detail rows. Everything degrades to "-" via DetailRow's empty-value
  // guard; derived values (power, time) are nullopt when not derivable.
  DetailRow("status", status_name, colors);
  DetailRow("health",
            sample.health.has_value() ? om::BatteryHealthName(*sample.health) : "",
            colors);
  DetailRow("current",
            sample.current_ua.has_value() ? FormatCurrent(*sample.current_ua) : "",
            colors);
  DetailRow("voltage",
            sample.voltage_uv.has_value() ? FormatVoltage(*sample.voltage_uv) : "",
            colors);
  if (const std::optional<double> mw = om::BatteryPowerMw(sample)) {
    DetailRow("power", FormatPower(*mw), colors);
  } else {
    DetailRow("power", "", colors);
  }
  if (const std::optional<double> full_h = om::BatteryTimeToFullH(sample)) {
    DetailRow("time", "to full " + FormatHours(*full_h), colors);
  } else if (const std::optional<double> empty_h =
                 om::BatteryTimeToEmptyH(sample)) {
    DetailRow("time", "to empty " + FormatHours(*empty_h), colors);
  } else {
    DetailRow("time", "", colors);
  }
  DetailRow("temp",
            sample.temp_c.has_value() ? FormatTemp(*sample.temp_c) : "", colors);
  DetailRow("ac", sample.ac_online.has_value() ? OnlineState(*sample.ac_online) : "",
            colors);
  DetailRow("usb", sample.usb_online.has_value() ? OnlineState(*sample.usb_online) : "",
            colors);
  DetailRow("tech",
            sample.technology.has_value() ? *sample.technology : "", colors);
}

} // namespace om::ui