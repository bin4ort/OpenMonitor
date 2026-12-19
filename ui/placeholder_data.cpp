// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "ui/placeholder_data.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <thread>

namespace om::ui {

namespace {

// Deterministic hash -> [0,1): stable jitter per sample interval.
float Hash01(uint64_t x) {
    x ^= x >> 33;
    x *= 0xFF51AFD7ED558CCDULL;
    x ^= x >> 33;
    x *= 0xC4CEB9FE1A85EC53ULL;
    x ^= x >> 33;
    return static_cast<float>(x & 0xFFFFFFULL) / static_cast<float>(0x1000000ULL);
}

float ClampPct(float v) { return std::clamp(v, 0.0f, 100.0f); }

constexpr double kTau = 6.283185307179586;

} // namespace

PlaceholderDataSource::PlaceholderDataSource() {
    const int hw = static_cast<int>(std::thread::hardware_concurrency());
    core_count_ = hw > 0 ? hw : 4;
    per_core_current_.resize(static_cast<size_t>(core_count_));
    core_hist_.resize(static_cast<size_t>(core_count_));

    // Plausible device placeholders (NOT real values): 8 GiB RAM, 6 GiB zram.
    mem_.total_mib = 7734.0f;
    mem_.swap_total_mib = 6144.0f;
    mem_.zram_active = true;

    // Placeholder "top consumers". The visible-scope constraint (SPEC §7.4)
    // means the real list will usually contain far fewer entries.
    static const struct {
        int pid;
        const char* name;
        const char* state;
        float cpu;
        float rss;
    } kProcs[] = {
        {812, "system_server", "S", 14.0f, 412.0f},
        {641, "surfaceflinger", "S", 9.5f, 188.0f},
        {1204, "com.android.systemui", "S", 6.0f, 233.0f},
        {2387, "org.openmonitor", "R", 2.5f, 96.0f}, // ourselves (SPEC §7.4)
        {509, "zygote64", "S", 1.5f, 154.0f},
        {388, "netd", "S", 0.8f, 22.0f},
    };
    for (const auto& p : kProcs) {
        processes_.push_back(ProcessSample{.pid = p.pid,
                                           .name = p.name,
                                           .state = p.state,
                                           .cpu_percent = p.cpu,
                                           .rss_mib = p.rss});
    }
    EvaluateCurrent(0.0);
}

int PlaceholderDataSource::CoreCount() const { return core_count_; }

void PlaceholderDataSource::Update(float dt_seconds) {
    if (dt_seconds < 0.0f) dt_seconds = 0.0f;
    if (dt_seconds > 5.0f) dt_seconds = 5.0f; // clamp after stalls (e.g. resume)
    t_ += dt_seconds;
    EvaluateCurrent(t_);
    sample_accum_ += dt_seconds;
    while (sample_accum_ >= kSampleInterval) {
        sample_accum_ -= kSampleInterval;
        PushHistorySample();
    }
}

void PlaceholderDataSource::EvaluateCurrent(double t) {
    const uint64_t bucket = static_cast<uint64_t>(t / kSampleInterval);
    const float jitter = Hash01(bucket) * 8.0f - 4.0f;
    cpu_.total_percent = ClampPct(24.0f + 14.0f * std::sin(kTau * t / 29.0 + 0.7)
                                      + 7.0f * std::sin(kTau * t / 8.3 + 2.1) + jitter);
    for (int c = 0; c < core_count_; ++c) {
        const double period = 17.0 + 3.1 * c;
        const float v =
            22.0f + (16.0f - static_cast<float>(c)) * std::sin(kTau * t / period + 1.3 * c)
            + 6.0f * std::sin(kTau * t / (5.7 + 0.9 * c))
            + Hash01(bucket * 31 + static_cast<uint64_t>(c)) * 10.0f - 5.0f;
        per_core_current_[static_cast<size_t>(c)] = ClampPct(v);
    }
    cpu_.per_core_percent =
        std::span<const float>(per_core_current_.data(), per_core_current_.size());
    // Load averages: plausible wander, clamped >= 0.
    cpu_.load_1 = std::max(
        0.0f, 1.8f + 1.2f * static_cast<float>(std::sin(t / 37.0)) + Hash01(bucket) * 0.6f - 0.3f);
    cpu_.load_5 =
        std::max(0.0f, cpu_.load_1 * 0.9f + 0.4f * static_cast<float>(std::sin(t / 91.0)));
    cpu_.load_15 =
        std::max(0.0f, cpu_.load_1 * 0.8f + 0.3f * static_cast<float>(std::sin(t / 173.0)));
    // Freq / governor / temp: intentionally "unavailable" so the UI's
    // degradation path (SPEC §7 "-" rendering) is exercised. The real adapter
    // fills these from /sys best-effort (may legitimately be absent).
    cpu_.max_freq_mhz = -1.0f;
    cpu_.max_temp_c = -1.0f;
    cpu_.governor = {};

    const float mem_pct =
        ClampPct(58.0f + 13.0f * std::sin(kTau * t / 53.0 + 0.4) + Hash01(bucket * 7) * 4.0f - 2.0f);
    mem_.used_mib = mem_.total_mib * mem_pct / 100.0f;
    mem_.available_mib = mem_.total_mib - mem_.used_mib;
    const float swap_pct = ClampPct(12.0f + 9.0f * std::sin(kTau * t / 71.0 + 1.9));
    mem_.swap_used_mib = mem_.swap_total_mib * swap_pct / 100.0f;
}

void PlaceholderDataSource::PushHistorySample() {
    auto push = [](std::vector<float>& v, float x) {
        v.push_back(x);
        if (v.size() > static_cast<size_t>(kHistoryCapacity)) v.erase(v.begin());
    };
    push(total_hist_, cpu_.total_percent);
    for (int c = 0; c < core_count_; ++c)
        push(core_hist_[static_cast<size_t>(c)], per_core_current_[static_cast<size_t>(c)]);
    push(mem_used_hist_,
         mem_.total_mib > 0.0f ? mem_.used_mib * 100.0f / mem_.total_mib : 0.0f);
    push(mem_swap_hist_,
         mem_.swap_total_mib > 0.0f ? mem_.swap_used_mib * 100.0f / mem_.swap_total_mib : 0.0f);
}

CpuSample PlaceholderDataSource::GetCpu() { return cpu_; }

MemSample PlaceholderDataSource::GetMem() { return mem_; }

std::span<const ProcessSample> PlaceholderDataSource::TopProcesses() {
    return std::span<const ProcessSample>(processes_);
}

NetSample PlaceholderDataSource::GetNet() {
    // Minimal placeholder: no synthetic net series — empty interfaces and an
    // unavailable TCP count exercise the NET tab's degradation paths.
    return NetSample{};
}

std::span<const float> PlaceholderDataSource::CpuTotalHistory() {
    return std::span<const float>(total_hist_);
}

std::span<const float> PlaceholderDataSource::CpuCoreHistory(int core) {
    if (core < 0 || core >= core_count_) return {};
    return std::span<const float>(core_hist_[static_cast<size_t>(core)]);
}

std::span<const float> PlaceholderDataSource::MemUsedHistory() {
    return std::span<const float>(mem_used_hist_);
}

std::span<const float> PlaceholderDataSource::MemSwapHistory() {
    return std::span<const float>(mem_swap_hist_);
}

std::span<const float> PlaceholderDataSource::NetRxHistory() { return {}; }

std::span<const float> PlaceholderDataSource::NetTxHistory() { return {}; }

} // namespace om::ui