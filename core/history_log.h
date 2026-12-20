// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Persistent 7-day system-load history (issue #15): a tiny, corruption-tolerant
// append-only log of periodic samples plus hourly aggregation for the HIST
// tab. Plain-text records (one per line) inside the app-private files
// directory. Pure POSIX — no Android dependencies, fully host-testable
// (same contract as the other core/ collectors: injectable paths, never
// throws, degrades to "unavailable" instead of fabricating — SPEC §7).
//
// Record line format (one per line, oldest first):
//   "<epoch_s> <cpu_total_pct> <mem_used_pct> <core_count>\n"
// e.g. "1766312345 12.34 56.78 8". Percentages carry two decimals; -1.00 is
// the "unavailable" sentinel for a field. Parsing is strict (exactly four
// whitespace-separated fields, fully consumed numbers) but corruption-tolerant:
// malformed lines are skipped and counted, never fatal, and a fresh Open()
// rewrites the file so the log self-heals.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace om {

// Retention window: 7 days of samples (issue #15).
inline constexpr double kHistoryRetentionS = 604800.0;
// Aggregation granularity: one hourly bucket.
inline constexpr double kHistoryHourS = 3600.0;

// One logged sample. Percentages < 0 (convention: -1) mean "unavailable" —
// the field was not measurable at sample time (SPEC §7: degrade, never
// fabricate). core_count 0 means the per-core view was unavailable.
struct HistorySample {
    std::int64_t timestamp_s = 0; // wall-clock, UTC epoch seconds
    float cpu_total_pct = -1.0f;
    float mem_used_pct = -1.0f;
    int core_count = 0;
};

// One hourly bucket produced by AggregateHistoryHourly. cpu_avg_pct /
// mem_avg_pct < 0 means the bucket holds no valid samples for that metric —
// the graph renders it as a gap (history_graph sanitizes negatives to NaN,
// issue #9). sample_count counts every record in the bucket, including ones
// with no valid metric (they still prove the logger was alive).
struct HistoryHourBucket {
    std::int64_t hour_start_s = 0; // bucket start (hour boundary, UTC)
    float cpu_avg_pct = -1.0f;
    float mem_avg_pct = -1.0f;
    int sample_count = 0;
};

// Tunables for HistoryLog. With the default 5 s sampling tick (issue #15),
// flush_sample_count = 12 batches ~60 s of samples per write; the time
// trigger bounds staleness independently of the tick. flush_seconds <= 0
// means "flush on every Append" (used deterministically by tests).
struct HistoryLogOptions {
    int flush_sample_count = 12;
    double flush_seconds = 60.0;
    double retention_seconds = kHistoryRetentionS;
};

// Strict line parser. Returns false (and leaves `out` untouched) on any
// malformed input: wrong field count, non-numeric or non-finite fields,
// timestamp <= 0, negative core count, trailing garbage, embedded NULs.
// Leading/trailing whitespace around the four fields is tolerated.
[[nodiscard]] bool ParseHistoryLine(std::string_view line, HistorySample& out) noexcept;

// Read every valid record from `path` in file order. Missing file => empty
// result (not an error). Malformed lines are skipped; when `skipped_out` is
// non-null it receives the count of skipped lines.
[[nodiscard]] std::vector<HistorySample> ReadHistoryFile(const std::string& path,
                                                         std::size_t* skipped_out = nullptr);

// Aggregate samples into fixed hourly buckets covering the retention window
// ending at `now_s`: buckets span hour boundaries from floor((now-retention)/
// hour) to floor(now/hour) inclusive (168-169 buckets for the defaults).
// Empty input => empty result (the UI shows its empty state). Samples
// outside the window (or with impossible timestamps) are ignored; per-bucket
// averages use only finite, non-negative metric values.
[[nodiscard]] std::vector<HistoryHourBucket> AggregateHistoryHourly(
    std::span<const HistorySample> samples, double now_s, double retention_s);

// Default app-private log directory: "/data/data/<pkg>/files/history", where
// <pkg> is the basename of the process's argv[0] from `cmdline_path` (the
// first NUL-terminated token, minus any ":suffix" process tag). Returns
// nullopt when the cmdline cannot be read — the caller degrades (history
// logging off), never guesses a fallback location. Injectable path for tests.
[[nodiscard]] std::optional<std::string>
DefaultHistoryDir(const std::string& cmdline_path = "/proc/self/cmdline");

// Append-only 7-day history log. Lifecycle (Open/Close) is single-threaded;
// Append/Flush/ReadAll/HourlyBuckets are thread-safe (one mutex). Every
// failure path degrades silently (SPEC §7): a log that cannot be opened or
// written simply stops accumulating — the app keeps running.
class HistoryLog {
public:
    HistoryLog() = default;
    ~HistoryLog();
    HistoryLog(const HistoryLog&) = delete;
    HistoryLog& operator=(const HistoryLog&) = delete;

    // Create `dir` if needed, open <dir>/history.log for append, and prune
    // records older than opts.retention_seconds (rewriting the file via a
    // temp file + rename only when something was pruned or dropped).
    // Returns false when the directory or file cannot be opened — the log
    // stays closed and every later operation is a no-op.
    bool Open(const std::string& dir, const HistoryLogOptions& opts = {});

    // Flush + close. Idempotent; the destructor calls it.
    void Close();

    [[nodiscard]] bool IsOpen() const;
    [[nodiscard]] std::string path() const;

    // Buffer one sample; flushes when the batch-count or batch-time trigger
    // fires. Non-finite metrics are sanitized to the -1 sentinel here (they
    // would not survive a parse round-trip anyway). No-op when closed.
    void Append(HistorySample sample);

    // Write buffered samples to disk. No-op when closed / nothing buffered.
    void Flush();

    // Persist pending samples, then read every valid record from the file
    // (file order = oldest first). Works without Open() only when the log
    // was opened before (path_ remembers the location). Non-const because
    // it flushes the pending batch first.
    [[nodiscard]] std::vector<HistorySample> ReadAll();

    // ReadAll aggregated into hourly buckets ending at `now_s` (same rules
    // as AggregateHistoryHourly, with the log's retention window).
    [[nodiscard]] std::vector<HistoryHourBucket> HourlyBuckets(double now_s);

    // Malformed lines seen by the most recent ReadAll()/HourlyBuckets()
    // (diagnostics for the corruption-tolerance path; SPEC §7).
    [[nodiscard]] std::size_t skipped_lines() const;

    // <dir>/history.log for any directory.
    [[nodiscard]] static std::string LinePath(const std::string& dir);

private:
    void CloseLocked() noexcept;
    void FlushLocked() noexcept;

    mutable std::mutex mu_;
    std::FILE* fp_ = nullptr;
    std::string path_;
    HistoryLogOptions opts_{};
    std::vector<HistorySample> buffer_;
    std::chrono::steady_clock::time_point last_flush_{};
    mutable std::size_t skipped_ = 0;
};

} // namespace om