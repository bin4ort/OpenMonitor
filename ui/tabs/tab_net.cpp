// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/tabs/tab_net.h"

#include <cinttypes>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "ui/data_source.h"
#include "ui/tabs/tab_shell.h"
#include "ui/widgets/history_graph.h"

namespace om::ui {

namespace {

// Byte-rate formatting (SPEC §6 human-readable numbers):
// B/s -> KiB/s -> MiB/s -> GiB/s. Negative or NaN = unavailable -> "-"
// (SPEC §7: degrade, never fabricate).
std::string FormatRate(float bps) {
    if (!(bps >= 0.0f)) return "-";
    constexpr float kKiB = 1024.0f;
    constexpr float kMiB = kKiB * 1024.0f;
    constexpr float kGiB = kMiB * 1024.0f;
    char buf[32];
    if (bps < kKiB) {
        std::snprintf(buf, sizeof(buf), "%.0f B/s", bps);
    } else if (bps < kMiB) {
        std::snprintf(buf, sizeof(buf), "%.1f KiB/s", bps / kKiB);
    } else if (bps < kGiB) {
        std::snprintf(buf, sizeof(buf), "%.1f MiB/s", bps / kMiB);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f GiB/s", bps / kGiB);
    }
    return std::string(buf);
}

// Cumulative byte totals: B -> KiB -> MiB -> GiB -> TiB.
std::string FormatTotal(std::uint64_t bytes) {
    constexpr double kKiB = 1024.0;
    constexpr double kMiB = kKiB * 1024.0;
    constexpr double kGiB = kMiB * 1024.0;
    constexpr double kTiB = kGiB * 1024.0;
    const double b = static_cast<double>(bytes);
    char buf[32];
    if (b < kKiB) {
        std::snprintf(buf, sizeof(buf), "%" PRIu64 " B", bytes);
    } else if (b < kMiB) {
        std::snprintf(buf, sizeof(buf), "%.1f KiB", b / kKiB);
    } else if (b < kGiB) {
        std::snprintf(buf, sizeof(buf), "%.1f MiB", b / kMiB);
    } else if (b < kTiB) {
        std::snprintf(buf, sizeof(buf), "%.2f GiB", b / kGiB);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f TiB", b / kTiB);
    }
    return std::string(buf);
}

// Aggregate current rate: the source's aggregate history is authoritative
// (newest sample = current). With no usable history yet, fall back to the
// sum of the per-interface rates that are available. <0 = nothing known.
float AggregateRate(std::span<const float> hist,
                    std::span<const NetIfaceView> ifaces, bool rx) {
    if (!hist.empty() && hist.back() >= 0.0f) return hist.back();
    float sum = 0.0f;
    bool any = false;
    for (const NetIfaceView& iface : ifaces) {
        const float v = rx ? iface.rx_bps : iface.tx_bps;
        if (v >= 0.0f) {
            sum += v;
            any = true;
        }
    }
    return any ? sum : -1.0f;
}

// One interface row: name + rx/tx rates + totals, then (dim, only when
// something actually happened) the cumulative errors/drops. They default to
// 0, so silence is less noise than a row of zeros.
void DrawIfaceRow(const NetIfaceView& iface, const ThemeColors& colors) {
    // Pad the name so the rate columns line up (monospace font).
    std::string name(iface.name);
    while (name.size() < 14) name += ' ';

    ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
    ImGui::TextUnformatted(name.data(), name.data() + name.size());
    ImGui::PopStyleColor();
    ImGui::SameLine();
    // TextWrapped (not Text): at high density scales the rate/total line
    // wraps instead of clipping at the window edge (issue #2 follow-up:
    // "NET graph needs scaling work" — density cap raised in f3a733b).
    ImGui::TextWrapped("rx %s \xc2\xb7 tx %s \xc2\xb7 total %s / %s",
                       FormatRate(iface.rx_bps).c_str(),
                       FormatRate(iface.tx_bps).c_str(),
                       FormatTotal(iface.rx_bytes_total).c_str(),
                       FormatTotal(iface.tx_bytes_total).c_str());

    if (iface.rx_errors != 0 || iface.rx_drops != 0 ||
        iface.tx_errors != 0 || iface.tx_drops != 0) {
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::Text("since boot: errors rx %" PRIu64 " / tx %" PRIu64
                    " \xc2\xb7 drops rx %" PRIu64 " / tx %" PRIu64,
                    iface.rx_errors, iface.tx_errors, iface.rx_drops, iface.tx_drops);
        ImGui::PopStyleColor();
    }
}

void DrawIfaceRows(const NetSample& net, const ThemeColors& colors,
                   bool aggregate_known) {
    if (net.interfaces.empty()) {
        // Graceful empty state. Two honest variants (SPEC §7): with a real
        // device-wide aggregate (Android TrafficStats path, issue #2 —
        // per-interface rows need API 31+ and resolvable names) say so;
        // otherwise /proc/net/dev is unreadable, or only loopback is
        // present (excluded by default). No crash, no fabricated rows.
        ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
        ImGui::TextUnformatted(
            aggregate_known
                ? "device-wide aggregate only \xc2\xb7 per-interface data unavailable"
                : "no interfaces visible");
        ImGui::PopStyleColor();
        return;
    }
    for (const NetIfaceView& iface : net.interfaces) {
        DrawIfaceRow(iface, colors);
    }
}

} // namespace

void DrawNetTab(IDataSource& data, const ThemeColors& colors) {
    const NetSample net = data.GetNet();
    const std::span<const float> rx_hist = data.NetRxHistory();
    const std::span<const float> tx_hist = data.NetTxHistory();
    const bool landscape = IsLandscape();

    // Headline (SPEC §6 top band): aggregate RX rate, big; the dim meta line
    // carries TX, the interface count and the TCP established count.
    // Unavailable values render as "-" (SPEC §7).
    const float rx_agg = AggregateRate(rx_hist, net.interfaces, true);
    const float tx_agg = AggregateRate(tx_hist, net.interfaces, false);
    const std::string rx_str = FormatRate(rx_agg);
    const std::string tx_str = FormatRate(tx_agg);
    // True when a device-wide aggregate rate is actually known (history
    // sample >= 0, or per-interface rates to sum). With no interface rows
    // the empty state uses it to say "aggregate only" instead of the bare
    // "no interfaces visible" (Android TrafficStats path, issue #2).
    const bool aggregate_known = rx_agg >= 0.0f || tx_agg >= 0.0f;

    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_bright);
    ImGui::PushFont(nullptr, kBaseFontSize * 2.2f);
    ImGui::TextUnformatted(rx_str.data(), rx_str.data() + rx_str.size());
    ImGui::PopFont();
    ImGui::PopStyleColor();

    char tcp_buf[16];
    if (net.tcp_established >= 0) {
        std::snprintf(tcp_buf, sizeof(tcp_buf), "%d", net.tcp_established);
    } else {
        std::snprintf(tcp_buf, sizeof(tcp_buf), "-");
    }
    const std::size_t n_ifaces = net.interfaces.size();
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text_dim);
    // TextWrapped: the meta line is the widest fixed string in the tab; at
    // high density scales it wraps instead of clipping (see DrawIfaceRow).
    ImGui::TextWrapped("tx %s \xc2\xb7 %zu interface%s \xc2\xb7 tcp established %s",
                       tx_str.c_str(), n_ifaces, n_ifaces == 1 ? "" : "s",
                       tcp_buf);
    ImGui::PopStyleColor();

    // Middle band: aggregate RX (filled) + TX (thin) history in the net
    // accent family. Empty histories simply draw nothing.
    std::vector<widgets::GraphSeries> series;
    series.push_back(widgets::GraphSeries{.label = "RX",
                                          .samples = rx_hist.data(),
                                          .count = static_cast<int>(rx_hist.size()),
                                          .color = colors.net,
                                          .filled = true,
                                          .line_weight = 2.0f});
    series.push_back(widgets::GraphSeries{.label = "TX",
                                          .samples = tx_hist.data(),
                                          .count = static_cast<int>(tx_hist.size()),
                                          .color = ImVec4(colors.net.x, colors.net.y,
                                                          colors.net.z, 0.5f),
                                          .filled = false,
                                          .line_weight = 1.0f});

    // Bottom band: per-interface rows. Portrait stacks graph over rows;
    // landscape puts them side by side (SPEC §6).
    const ImVec2 rest = ImGui::GetContentRegionAvail();
    if (landscape) {
        const float graph_w = rest.x * 0.62f - ImGui::GetStyle().ItemSpacing.x;
        ImGui::BeginChild("##net_graph", ImVec2(graph_w, rest.y));
        widgets::DrawHistoryGraph("##net_history", series,
                                  {.y_unit = "B/s", .auto_scale = true,
                                   .show_legend = true});
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##net_ifaces", ImVec2(0.0f, rest.y));
        DrawIfaceRows(net, colors, aggregate_known);
        ImGui::EndChild();
    } else {
        ImGui::BeginChild("##net_graph", ImVec2(rest.x, rest.y * 0.45f));
        widgets::DrawHistoryGraph("##net_history", series,
                                  {.y_unit = "B/s", .auto_scale = true,
                                   .show_legend = true});
        ImGui::EndChild();
        ImGui::BeginChild("##net_ifaces", ImVec2(0.0f, 0.0f)); // fills the rest
        DrawIfaceRows(net, colors, aggregate_known);
        ImGui::EndChild();
    }
}

} // namespace om::ui