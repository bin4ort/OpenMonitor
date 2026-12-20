// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// 7-day system-load history logger (issue #15): a background sampler thread
// appends CPU/memory samples to the on-device history log (core/history_log.h)
// every kHistoryTickMs, plus the UI-side loader that turns the log into the
// hourly buckets the HIST tab draws.
//
// Assembly hooks (app/native_entry.cpp — owned by the shell workstream):
//   - HistoryLoggerStart() in Init() next to InitBattery(), HistoryLoggerStop()
//     in Shutdown(). Both are idempotent and degrade silently (SPEC §7): if
//     the log cannot be opened, history stays off and the app runs unchanged.
//   - The HIST tab reads through the view registry (ui/tabs/tab_hist.h):
//     call LoadHistBuckets(), keep the returned vector alive, and publish it
//     with SetActiveHistView() when the tab is shown (file I/O — do it on the
//     UI thread, not per frame).
//
// Degradation (SPEC §7 / issue #8): every collector value that is unavailable
// is logged as the -1 sentinel (never fabricated). On platforms where
// /proc/stat is denied the CPU field stays -1 while memory keeps logging —
// the HIST tab renders the gaps honestly.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/history_log.h"
#include "core/om_core.hpp"
#include "ui/tabs/tab_hist.h"

namespace om::app {

// Sampler cadence: one sample every 5 s. With the log's default batching
// (flush_sample_count = 12, flush_seconds = 60) a batch fills in ~60 s, so
// at most ~60 s of samples are lost on a crash (documented trade-off).
inline constexpr int kHistoryTickMs = 5000;

// Start / stop the process-wide history logger (idempotent; safe from any
// thread, serialized internally). Start resolves the app-private log dir via
// om::DefaultHistoryDir() and opens the log; on any failure it logs a
// diagnostic and leaves history off (the app keeps running). Stop joins the
// sampler thread and closes the log.
void HistoryLoggerStart();
void HistoryLoggerStop();

// ---------------------------------------------------------------------------
// Test seam: the logger itself, with an injectable procfs root and log dir.
// The singleton above owns one of these in the app; tests construct their own
// (fixture-driven, short tick). Lifecycle (Start/Stop) is single-threaded per
// instance; TickOnce() is safe to call from the sampler thread OR from a test
// thread while the sampler thread is NOT running (the log itself is
// thread-safe; the CPU delta baseline is sampler-thread-local state).
// ---------------------------------------------------------------------------
class HistoryLogger {
public:
    HistoryLogger(om::ProcfsRoot proc_root, std::string history_dir,
                  om::HistoryLogOptions opts = {}, int tick_ms = kHistoryTickMs);
    ~HistoryLogger(); // stops the sampler thread if still running
    HistoryLogger(const HistoryLogger&) = delete;
    HistoryLogger& operator=(const HistoryLogger&) = delete;

    // Open the log and (by default) spawn the sampler thread. Returns false
    // (degraded: no thread, log stays closed) when the directory/file cannot
    // be opened. spawn_thread=false opens the log WITHOUT the sampler thread
    // — the test seam for driving TickOnce() synchronously (no background
    // cadence). Idempotent while running; restartable after Stop().
    bool Start(bool spawn_thread = true);

    // Signal stop, join the sampler thread, close the log. Idempotent; safe
    // to call when never started.
    void Stop();

    // One synchronous sample + append (the sampler thread body): reads
    // /proc/stat and /proc/meminfo through the injected root, computes the
    // CPU delta (first successful tick => -1 sentinel, delta semantics), and
    // appends one HistorySample. Returns false when the log is not open.
    bool TickOnce();

    // True while the log file is open (between a successful Start and Stop).
    [[nodiscard]] bool LogOpen() const;

private:
    void Run();

    om::ProcfsRoot proc_root_;
    std::string history_dir_;
    om::HistoryLogOptions opts_;
    int tick_ms_;
    om::HistoryLog log_;

    // CPU delta baseline — touched by the sampler thread only (Run/TickOnce).
    om::CpuDeltaEngine engine_;
    bool have_prev_cpu_ = false;
    double prev_cpu_mono_ = 0.0;

    std::mutex mu_;
    std::condition_variable cv_;
    std::atomic<bool> stop_{false};
    bool running_ = false; // guarded by mu_
    std::thread thread_;
};

// ---------------------------------------------------------------------------
// UI-side loader (HIST tab data path — NOT an IDataSource; the tab pulls
// through the SetActiveHistView registry like the BATT source).
// ---------------------------------------------------------------------------

// Hourly buckets from the app-private log (om::DefaultHistoryDir()). Empty
// when the dir cannot be resolved or the log has no valid records yet — the
// tab then shows its honest empty state.
[[nodiscard]] std::vector<om::ui::HistBucket> LoadHistBuckets();

// Same, from an explicit log directory (test seam). Read-only: the log file
// is never rewritten here (pruning happens on the next HistoryLogger::Start).
[[nodiscard]] std::vector<om::ui::HistBucket> LoadHistBucketsFromDir(
    const std::string& history_dir);

} // namespace om::app
