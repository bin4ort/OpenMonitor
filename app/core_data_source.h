// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Core-backed IDataSource — the real data layer behind the UI tabs.
//
// Architecture (SPEC §5, §7):
//  - One sampler thread runs a full sampling cycle per refresh interval
//    (default 1000 ms; taken from UiContext.settings.refresh_interval_ms at
//    construction): om::Sampler for CPU/memory, read_net_dev +
//    NetDeltaEngine + read_net_tcp_established for NET, ProcessScanner for
//    processes. Sampling never runs inside the render loop.
//  - Each cycle builds one immutable Published object (current values plus
//    linearized 300-sample histories, contiguous oldest->newest) and hands
//    it over via a mutex-protected std::shared_ptr<const Published>:
//    readers never observe torn state. (The C++20 std::atomic<shared_ptr>
//    specialization is NOT supported by the Android NDK's libc++ — verified
//    on r30/clang 21 — so the handoff uses a tiny mutex instead; the
//    critical section is a single pointer copy and getters are lock-free
//    via the thread-local view latch — see the .cpp.)
//  - The UI thread latches exactly one published view per frame in
//    Update(); every getter in that frame returns views into the same
//    immutable object. The latch is THREAD-LOCAL: each thread sees its
//    own latched publication, so an Update() (or a publish) on another
//    thread can never invalidate views a thread is holding. Returned
//    string_views/spans remain valid until that thread's next Update()/
//    TickOnce() or destruction of the data source. TickOnce() advances
//    the calling thread's view like Update() does, so sequential
//    tick-then-read driving (tests, headless) sees fresh data.
//  - Update(dt) is deliberately a near no-op: the sampler thread is
//    self-paced, so the frame delta does not drive sampling. Update()
//    ensures the sampler thread is running and latches the frame view.
//  - Pause()/Resume() (driven by app/sampler_hooks.cpp on
//    APP_CMD_PAUSE/RESUME) idle the sampler thread on a condition variable
//    — no busy-wait, nothing sampled while the app is backgrounded
//    (SPEC §4.1, §9 battery). Resume restarts with fresh delta baselines,
//    so rates are "unavailable" until the next full interval — the same
//    first-tick semantics the delta engines already implement.
//
// Degradation (SPEC §7): every collector value that is unavailable
// (nullopt / empty / missing node) is mapped onto the IDataSource
// conventions — negative floats, empty spans, empty string_views. Values
// are never fabricated.
//
// Test seam: TickOnce(elapsed_s) runs one sampling cycle synchronously on
// the calling thread (host tests drive fixtures deterministically with it;
// it is serialized against the sampler thread by an internal mutex).
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "core/gpu_npu.h"
#include "core/net.hpp"
#include "core/om_core.hpp"
#include "core/proc.hpp"
#include "ui/data_source.h"
#if defined(__ANDROID__)
#include "app/jni_net.h" // Android NET source state (issue #2) — host-safe header
#endif

namespace om::app {

// One immutable publication per sampling cycle. Owned exclusively by the
// sampler thread until published; then read-only forever. All string_views
// and spans inside the mapped UI structs point into this object's own
// storage (governor, per_core, proc_names, proc_states, iface_names,
// ifaces), so they stay valid for as long as a reader holds a reference
// to the publication — in practice, until the UI's next Update().
struct Published {
    std::uint64_t sequence = 0;      // monotonic publication counter
    double timestamp_s = 0.0;        // monotonic seconds at sample time
    int core_count = 0;              // 0 until per-core data exists (2nd tick)

    // Current values (frozen IDataSource shapes).
    om::ui::CpuSample cpu;
    om::ui::MemSample mem;
    std::vector<om::ui::ProcessSample> processes;  // sorted by CPU% desc
    om::ui::NetSample net;
    // GPU/NPU foundation (feat/gpu-npu-base, ADDITIVE): probe-driven devfreq
    // scan + optional Adreno kgsl / Mali vendor probes (core/gpu_npu.h).
    om::ui::GpuSample gpu;
    om::ui::NpuSample npu;

    // Storage backing the views/spans above.
    std::string governor;
    std::vector<float> per_core;
    // Frequency-meter storage (additive 2026-12-20, SPEC §6): per-core
    // current MHz aligned with `per_core` (index = core position, <0 =
    // unavailable). cpu.clusters' views point into the three cluster
    // storages below (policy name / governor / member cores), so they stay
    // valid exactly like the frozen views above.
    std::vector<float> per_core_freq;
    std::vector<std::string> cluster_policy_names;
    std::vector<std::string> cluster_governors;
    std::vector<std::vector<int>> cluster_cpus;
    std::vector<om::ui::CpuClusterFreq> clusters;
    std::vector<std::string> proc_names;
    std::vector<std::string> proc_states;
    std::vector<std::string> iface_names;
    std::vector<om::ui::NetIfaceView> ifaces;
    // GPU/NPU storage (same string_view-into-storage convention): parallel
    // name/kind/governor strings per classified devfreq bucket, plus the
    // device views and Adreno per-process GPU memory.
    std::vector<std::string> gpu_dev_names;
    std::vector<std::string> gpu_dev_kinds;
    std::vector<std::string> gpu_dev_govs;
    std::vector<om::ui::DevfreqDeviceView> gpu_devices;
    std::vector<om::ui::GpuProcMemView> gpu_proc_mem;
    std::vector<std::string> npu_dev_names;
    std::vector<std::string> npu_dev_kinds;
    std::vector<std::string> npu_dev_govs;
    std::vector<om::ui::DevfreqDeviceView> npu_devices;

    // Histories: contiguous, oldest->newest, linearized at tick time
    // (SPEC §5: the core rings wrap; published views never do).
    // Units follow the UI graph contracts (ui/data_source.h): CPU and MEM
    // histories are 0-100 percent (-1 = unavailable); NET histories are
    // bytes/s. See LinearizeHistories in the .cpp (issue #9: the MEM
    // histories used to publish MiB into a "%" graph).
    std::vector<float> cpu_total_hist;                // total busy %
    std::vector<std::vector<float>> cpu_core_hist;    // [core][sample] busy %
    std::vector<float> mem_used_hist;                 // RAM used %
    std::vector<float> mem_swap_hist;                 // swap used % (0 = no swap device)
    std::vector<float> net_rx_hist;                   // aggregate rx B/s
    std::vector<float> net_tx_hist;                   // aggregate tx B/s
};

class CoreDataSource final : public om::ui::IDataSource {
public:
    // `root` injects the procfs/sysfs location (SPEC §4.4); `refresh_interval_ms`
    // is clamped to [100, 10000] like OmUiRedrawDelayMs. The sampler thread
    // does NOT start here — the first Update() (first rendered frame) starts
    // it; tests drive TickOnce() directly without any thread.
    explicit CoreDataSource(om::ProcfsRoot root = {},
                            int refresh_interval_ms = 1000);
    ~CoreDataSource() override;

    CoreDataSource(const CoreDataSource&) = delete;
    CoreDataSource& operator=(const CoreDataSource&) = delete;

    // --- IDataSource (full frozen contract, including NET) ---------------
    // Called from the UI/render thread only (OmUiFrame), except in tests.
    int CoreCount() const override;
    void Update(float dt_seconds) override;
    om::ui::CpuSample GetCpu() override;
    om::ui::MemSample GetMem() override;
    std::span<const om::ui::ProcessSample> TopProcesses() override;
    om::ui::NetSample GetNet() override;
    om::ui::GpuSample GetGpu() override;
    om::ui::NpuSample GetNpu() override;
    std::span<const float> CpuTotalHistory() override;
    std::span<const float> CpuCoreHistory(int core) override;
    std::span<const float> MemUsedHistory() override;
    std::span<const float> MemSwapHistory() override;
    std::span<const float> NetRxHistory() override;
    std::span<const float> NetTxHistory() override;

    // --- Lifecycle (app shell hooks + tests) ------------------------------
    // Start the sampler thread (idempotent; also done lazily by Update).
    void Start();
    // Signal the sampler thread to idle (thread-safe; cheap). At most one
    // in-flight sampling cycle completes (drain), then the thread sleeps on
    // a condition variable — nothing is sampled while paused, no busy-wait.
    void Pause();
    // Resume sampling: drops all delta baselines first (under core_mutex_,
    // serialized against TickOnce), so rates report "unavailable" until the
    // next full interval — the same first-tick semantics the delta engines
    // implement. Thread-safe; the only cost is waiting out at most one
    // in-flight sampling cycle.
    void Resume();
    bool IsPaused() const;
    // Refresh-interval changes take effect from the next wait cycle.
    void SetRefreshIntervalMs(int ms) noexcept override;
    int RefreshIntervalMs() const noexcept;
    // Loopback visibility for the NET tab (SPEC §6 settings toggle):
    // false (default) drops "lo" rows, matching read_net_dev's default.
    // Changing it mid-run is safe: interfaces that appear/disappear simply
    // report unavailable rates for one tick (NetDeltaEngine semantics).
    void SetIncludeLoopback(bool include) noexcept;
    bool IncludeLoopback() const noexcept;

    // --- Synchronous sampling cycle ---------------------------------------
    // One full sample with an explicit elapsed time (rate math). <0 or the
    // first-ever cycle marks rates unavailable, exactly like the delta
    // engines' first tick. Serialized against the sampler thread; intended
    // for deterministic test driving and manual/headless use. Advances the
    // calling thread's view latch to the new publication (do not hold views
    // across calls — same caveat as Update()).
    void TickOnce(double elapsed_s);

    // Monotonic count of published cycles (0 before the first tick).
    // Lets tests (and the app shell) observe that sampling happens — or
    // stops while paused.
    std::uint64_t PublishedSequence() const;

private:
    void Run();                    // sampler thread body
    void EnsureStarted();          // idempotent thread start (Update path)
    void ResetSamplingState();     // drop delta baselines (after resume)
    std::shared_ptr<const Published> CurrentView() const;

    // Mapping of one sampler cycle into a fresh Published object. Each runs
    // under core_mutex_ (from TickOnce) and appends to `pub` in place; the
    // string_views/spans inside the mapped structs point into `pub`'s own
    // storage, so `pub` must outlive every reader's latch (it does: readers
    // hold shared_ptr references, see the thread_local latch in the .cpp).
    void MapCpu(Published& pub, const om::Snapshot& snap) const;
    void MapMem(Published& pub, const om::Snapshot& snap) const;
    // MapNet/MapProcs are non-const: they advance the delta engines' state.
    void MapNet(Published& pub, double elapsed_s);
#if defined(__ANDROID__)
    // Android-only NET mapping via android.net.TrafficStats (issue #2):
    // device-wide deltas feed the aggregate history rings; per-interface
    // rows are best-effort (API 31+). The procfs MapNet path above stays
    // the host/test path — read_net_dev is SELinux-denied on device (see
    // app/jni_net.h for the measured evidence).
    void MapNetTrafficStats(Published& pub, double elapsed_s);
#endif
    void MapProcs(Published& pub, double elapsed_s);
    // GPU/NPU (feat/gpu-npu-base): probe-driven sysfs scan each cycle — cheap
    // (a handful of small virtual files), const, no delta state.
    void MapGpu(Published& pub) const;
    void MapNpu(Published& pub) const;
    void LinearizeHistories(Published& pub) const;

    // Immutable roots + engines; mutated only by the sampler thread
    // (TickOnce / Run), serialized by core_mutex_.
    om::ProcfsRoot root_;
    om::Sampler sampler_;
    om::NetDeltaEngine net_engine_;
    om::ProcessScanner proc_scanner_;
    om::RingBuffer<float, om::kHistoryCapacity> net_rx_ring_;
    om::RingBuffer<float, om::kHistoryCapacity> net_tx_ring_;
#if defined(__ANDROID__)
    // Android NET source state (issue #2, additive): the device-wide
    // TrafficStats baseline that feeds the aggregate history rings
    // (MapNetTrafficStats). Dropped by ResetSamplingState like every other
    // delta baseline (Resume -> first-tick semantics).
    std::optional<om::app::NetTrafficTotals> prev_net_traffic_totals_;
#endif
    std::mutex core_mutex_;

    // Publication handoff: the sampler thread stores, reader threads load.
    // std::atomic<std::shared_ptr<T>> (C++20) is not available in the
    // Android NDK's libc++ (verified on r30/clang 21: the primary template
    // rejects non-trivially-copyable types), so the handoff is a mutex
    // whose critical section is a single pointer copy. Readers never block
    // on sampling work (that runs under core_mutex_, which the handoff does
    // not touch), and getters are lock-free in steady state via the
    // thread-local view latch: only Update() and the first getter per
    // instance take pub_mutex_.
    mutable std::mutex pub_mutex_;
    std::shared_ptr<const Published> published_;
    std::atomic<std::uint64_t> publish_seq_{0};
    // Unique monotonic instance generation: identifies this instance in the
    // .cpp's thread-local view latch, so a stale latch left by a previous
    // instance on the same thread can never serve its data.
    std::uint64_t instance_gen_ = 0;

    // Sampling configuration (read by the sampler thread each cycle).
    std::atomic<int> refresh_interval_ms_{1000};
    std::atomic<bool> include_loopback_{false};

    // Thread control; all plain state guarded by run_mutex_ (mutable so the
    // const getters/IsPaused can lock it).
    std::thread thread_;
    mutable std::mutex run_mutex_;
    std::condition_variable run_cv_;
    bool started_ = false;
    bool paused_ = false;
    bool stopping_ = false;
};

// --- App-shell lifecycle registry ------------------------------------------
// SamplerPause()/SamplerResume() (app/sampler_hooks.cpp) run on the
// NativeActivity worker thread and need to reach the one CoreDataSource the
// app owns (created in OmUiInit). The instance registers itself at
// construction and unregisters at destruction — the app has exactly one,
// so "most recently constructed" is the active one. Tests construct many
// instances but never call the hooks.
void SetActiveCoreDataSource(CoreDataSource* source) noexcept;
CoreDataSource* GetActiveCoreDataSource() noexcept;

}  // namespace om::app
