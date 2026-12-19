// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Synthetic stand-in data source (PLACEHOLDER — no real metrics yet).
// Generates smooth, deterministic pseudo-random series so every graph, list
// and degradation path is exercised end-to-end until the core collectors
// land. While this source is active the tab bar shows a "SIMULATED DATA"
// badge (SPEC §7 honesty: no fake data presented as real).
#pragma once

#include "ui/data_source.h"

#include <vector>

namespace om::ui {

class PlaceholderDataSource final : public IDataSource {
public:
    PlaceholderDataSource();

    int CoreCount() const override;
    void Update(float dt_seconds) override;
    CpuSample GetCpu() override;
    MemSample GetMem() override;
    std::span<const ProcessSample> TopProcesses() override;
    // NET contract: the placeholder has no net story — empty interfaces,
    // unavailable TCP count, empty histories (degradation paths exercised).
    NetSample GetNet() override;
    std::span<const float> CpuTotalHistory() override;
    std::span<const float> CpuCoreHistory(int core) override;
    std::span<const float> MemUsedHistory() override;
    std::span<const float> MemSwapHistory() override;
    std::span<const float> NetRxHistory() override;
    std::span<const float> NetTxHistory() override;

private:
    // SPEC §5: 300-sample history (5 min at the default 1 s tick).
    static constexpr int kHistoryCapacity = 300;
    static constexpr float kSampleInterval = 1.0f; // seconds between history samples

    void EvaluateCurrent(double t);
    void PushHistorySample();

    int core_count_ = 4;
    double t_ = 0.0;            // simulated elapsed seconds
    double sample_accum_ = 0.0; // time until the next history sample

    std::vector<float> total_hist_;
    std::vector<std::vector<float>> core_hist_;
    std::vector<float> mem_used_hist_;
    std::vector<float> mem_swap_hist_;

    CpuSample cpu_;
    std::vector<float> per_core_current_;
    MemSample mem_;
    std::vector<ProcessSample> processes_;
};

} // namespace om::ui