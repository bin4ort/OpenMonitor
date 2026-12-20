// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "app/history_logger.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <memory>
#include <optional>
#include <utility>

// Logging: logcat on Android, stderr elsewhere. The guard (rather than the
// unconditional <android/log.h> used by the other app files) keeps this file
// host-compilable so tests/test_history_logger.cpp can exercise the sampler
// seam against fixtures; the app build takes the Android branch.
#ifdef __ANDROID__
#include <android/log.h>
#define OM_LOG_INFO(...) \
    __android_log_print(ANDROID_LOG_INFO, "OpenMonitor", __VA_ARGS__)
#else
#define OM_LOG_INFO(...) std::fprintf(stderr, __VA_ARGS__)
#endif

namespace om::app {

namespace {

// Process-wide logger instance (the app owns exactly one; tests construct
// their own HistoryLogger directly). Guarded by g_logger_mutex.
std::mutex g_logger_mutex;
std::unique_ptr<HistoryLogger> g_logger;

} // namespace

// ---------------------------------------------------------------------------
// HistoryLogger
// ---------------------------------------------------------------------------

HistoryLogger::HistoryLogger(om::ProcfsRoot proc_root, std::string history_dir,
                             om::HistoryLogOptions opts, int tick_ms)
    : proc_root_(std::move(proc_root)), history_dir_(std::move(history_dir)),
      opts_(opts), tick_ms_(tick_ms > 0 ? tick_ms : kHistoryTickMs) {}

HistoryLogger::~HistoryLogger() { Stop(); }

bool HistoryLogger::Start(bool spawn_thread) {
    std::lock_guard<std::mutex> lock(mu_);
    if (running_) return true; // already running (idempotent)
    stop_ = false;
    if (!log_.Open(history_dir_, opts_)) {
        // Degraded (SPEC §7): no log, no thread — the app keeps running and
        // the HIST tab shows its empty state.
        return false;
    }
    running_ = true;
    if (spawn_thread) thread_ = std::thread([this] { Run(); });
    return true;
}

void HistoryLogger::Stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    cv_.notify_one(); // wake the sampler thread out of its wait_for
    if (thread_.joinable()) thread_.join();
    log_.Close(); // idempotent; flushes any pending batch
    {
        std::lock_guard<std::mutex> lock(mu_);
        running_ = false;
    }
}

bool HistoryLogger::LogOpen() const { return log_.IsOpen(); }

void HistoryLogger::Run() {
    // Self-paced: tick, then wait up to tick_ms (waking early on stop). The
    // first tick runs immediately so memory logging starts at once; the CPU
    // field is the -1 sentinel until the second successful /proc/stat read
    // (delta semantics — never fabricated).
    while (true) {
        TickOnce();
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait_for(lock, std::chrono::milliseconds(tick_ms_),
                     [this] { return stop_.load(std::memory_order_relaxed); });
        if (stop_.load(std::memory_order_relaxed)) break;
    }
}

bool HistoryLogger::TickOnce() {
    if (!log_.IsOpen()) return false;

    // CPU: delta-based. First successful read stores the baseline and yields
    // the -1 sentinel; later reads compute busy% against it. A failed read
    // (e.g. /proc/stat denied, issue #8) leaves the baseline untouched, so
    // the next success deltas against the last GOOD sample — honest, never
    // a fabricated zero.
    float cpu_pct = -1.0f;
    const om::CpuStatSample cpu = om::read_cpu_stat(proc_root_);
    if (cpu.ok && cpu.total.has_value()) {
        const double now = om::monotonic_seconds();
        const double elapsed = have_prev_cpu_ ? (now - prev_cpu_mono_) : 0.0;
        const om::CpuUsage usage = engine_.update(cpu, elapsed);
        if (usage.total_busy_pct.has_value()) {
            cpu_pct = static_cast<float>(*usage.total_busy_pct);
        }
        prev_cpu_mono_ = now;
        have_prev_cpu_ = true;
    }
    const int core_count = cpu.ok ? static_cast<int>(cpu.cores.size()) : 0;

    // Memory: used = MemTotal - MemAvailable (SPEC §7 convention).
    float mem_pct = -1.0f;
    const om::MemInfo mem = om::read_meminfo(proc_root_);
    if (mem.ok && mem.mem_total_kb.has_value() && *mem.mem_total_kb > 0) {
        if (const std::optional<std::uint64_t> used = mem.used_kb()) {
            mem_pct = static_cast<float>(
                100.0 * static_cast<double>(*used) /
                static_cast<double>(*mem.mem_total_kb));
        }
    }

    om::HistorySample sample{};
    sample.timestamp_s = static_cast<std::int64_t>(std::time(nullptr));
    sample.cpu_total_pct = cpu_pct; // HistoryLog::Append sanitizes anyway
    sample.mem_used_pct = mem_pct;
    sample.core_count = core_count;
    log_.Append(sample);
    return true;
}

// ---------------------------------------------------------------------------
// UI-side loader
// ---------------------------------------------------------------------------

std::vector<om::ui::HistBucket> LoadHistBucketsFromDir(const std::string& history_dir) {
    // Read-only path (no HistoryLog::Open here): the log file is never
    // rewritten by a UI load — pruning belongs to the next logger Start().
    const std::vector<om::HistorySample> samples =
        om::ReadHistoryFile(om::HistoryLog::LinePath(history_dir));
    if (samples.empty()) return {};
    const std::vector<om::HistoryHourBucket> buckets =
        om::AggregateHistoryHourly(samples, static_cast<double>(std::time(nullptr)),
                                   om::kHistoryRetentionS);
    std::vector<om::ui::HistBucket> out;
    out.reserve(buckets.size());
    for (const om::HistoryHourBucket& b : buckets) {
        om::ui::HistBucket ub{};
        ub.hour_start_s = b.hour_start_s;
        ub.cpu_avg_pct = b.cpu_avg_pct;
        ub.mem_avg_pct = b.mem_avg_pct;
        ub.sample_count = b.sample_count;
        out.push_back(ub);
    }
    return out;
}

std::vector<om::ui::HistBucket> LoadHistBuckets() {
    const std::optional<std::string> dir = om::DefaultHistoryDir();
    if (!dir.has_value()) return {}; // cmdline unreadable — degrade, never guess
    return LoadHistBucketsFromDir(*dir);
}

// ---------------------------------------------------------------------------
// Process-wide lifecycle (assembly hooks for native_entry.cpp)
// ---------------------------------------------------------------------------

void HistoryLoggerStart() {
    std::lock_guard<std::mutex> lock(g_logger_mutex);
    if (g_logger != nullptr) return; // already running (Stop() resets under
                                      // the same mutex, so non-null == running)
    const std::optional<std::string> dir = om::DefaultHistoryDir();
    if (!dir.has_value()) {
        OM_LOG_INFO("history: app files dir unresolvable; history off");
        return;
    }
    auto logger = std::make_unique<HistoryLogger>(om::ProcfsRoot{}, *dir);
    if (!logger->Start()) {
        OM_LOG_INFO("history: cannot open %s; history off",
                    om::HistoryLog::LinePath(*dir).c_str());
        return;
    }
    OM_LOG_INFO("history: logging to %s (tick %d ms)",
                om::HistoryLog::LinePath(*dir).c_str(), kHistoryTickMs);
    g_logger = std::move(logger);
}

void HistoryLoggerStop() {
    std::lock_guard<std::mutex> lock(g_logger_mutex);
    if (g_logger != nullptr) {
        g_logger->Stop();
        g_logger.reset();
    }
}

} // namespace om::app
