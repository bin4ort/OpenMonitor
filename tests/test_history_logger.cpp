// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// History logger tests (app/history_logger.{h,cpp}, issue #15): the
// background sampler that feeds the 7-day history log and the UI-side hourly
// loader for the HIST tab.
//
// app/ is never linked into the host test binary (OM_BUILD_APP=OFF), so this
// test compiles the logger implementation directly into its own TU
// (#include "app/history_logger.cpp") — the same file the NDK app build
// compiles — and drives it through the injectable-procfs-root test seam with
// committed fixtures (real/stat_a -> real/stat_b delta, real/meminfo).
// The Android-only log macro falls back to stderr off-Android (see
// history_logger.cpp), which is what makes this host coverage possible.
//
// Coverage (SPEC §7 degradation + issue #8/#9 semantics):
//  - TickOnce: delta-based CPU (first tick => -1 sentinel, never fabricated),
//    memory = (Total - Available)/Total, core count from the stat snapshot;
//  - TickOnce: every collector unavailable => sentinel record still appended
//    (logging continues, gaps are honest);
//  - Start/Stop: LogOpen lifecycle, idempotent Start/Stop, sampler thread
//    appends on its own cadence, clean join, restartable;
//  - Start failure (unopenable dir) degrades to "history off", never throws;
//  - LoadHistBucketsFromDir: hourly aggregation mapping, read-only (the log
//    file is never rewritten by a UI load), missing/corrupt inputs degrade;
//  - LoadHistBuckets / HistoryLoggerStart: default-dir resolution degrades
//    gracefully on the host (no /data/data layout).

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/history_log.h"
#include "core/om_core.hpp"
#include "test_util.hpp"

// Compile the logger implementation into this TU (see header comment).
#include "app/history_logger.cpp"

namespace fs = std::filesystem;

namespace {

std::string ReadFileText(const fs::path& p) {
    std::FILE* fp = std::fopen(p.string().c_str(), "rb");
    if (fp == nullptr) return {};
    std::string out;
    char buf[4096];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) out.append(buf, n);
    std::fclose(fp);
    return out;
}

void WriteFileText(const fs::path& p, std::string_view content) {
    std::FILE* fp = std::fopen(p.string().c_str(), "wb");
    REQUIRE(fp != nullptr);
    if (!content.empty()) std::fwrite(content.data(), 1, content.size(), fp);
    std::fclose(fp);
}

// Self-cleaning temp directory (same pattern as test_history_log).
class TempDir {
public:
    explicit TempDir(std::string tag) {
        static std::atomic<unsigned> counter{0};
        const unsigned id = counter.fetch_add(1);
        dir_ = fs::temp_directory_path() /
               ("om_hist_logger_test_" + tag + "_" + std::to_string(id));
        std::error_code ec;
        fs::create_directories(dir_, ec);
        REQUIRE(!ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const fs::path& path() const noexcept { return dir_; }
    std::string str() const { return dir_.string(); }
    std::string log_file() const { return om::HistoryLog::LinePath(dir_.string()); }

private:
    fs::path dir_;
};

// Flush every append — deterministic assertions without waiting on batches.
om::HistoryLogOptions FlushEveryOption() {
    om::HistoryLogOptions o{};
    o.flush_sample_count = 1;
    o.flush_seconds = 0.0;
    return o;
}

// Expected memory pct straight from the fixture (SPEC §7: used = Total -
// Available). The record quantizes to 2 decimals, so allow 0.011 absolute.
double ExpectedMemPct(const std::string& meminfo_text) {
    const om::MemInfo mem = om::parse_meminfo(meminfo_text);
    REQUIRE(mem.ok);
    REQUIRE(mem.mem_total_kb.has_value());
    REQUIRE(*mem.mem_total_kb > 0);
    const std::optional<std::uint64_t> used = mem.used_kb();
    REQUIRE(used.has_value());
    return 100.0 * static_cast<double>(*used) /
           static_cast<double>(*mem.mem_total_kb);
}

} // namespace

TEST_SUITE("history logger") {

TEST_CASE("TickOnce logs fixture-driven cpu/mem samples with delta semantics") {
    TempDir dir("tick");
    const fs::path proc = dir.path() / "proc";
    fs::create_directories(proc);

    // First snapshot, then a later one: the delta between them is a valid
    // busy% (stat_a -> stat_b in the committed fixtures).
    const std::string stat_a = testutil::require_fixture("real/stat_a");
    const std::string stat_b = testutil::require_fixture("real/stat_b");
    const std::string meminfo = testutil::require_fixture("real/meminfo");
    WriteFileText(proc / "stat", stat_a);
    WriteFileText(proc / "meminfo", meminfo);

    om::app::HistoryLogger logger(om::ProcfsRoot(proc.string()), dir.str(),
                                  FlushEveryOption());
    REQUIRE(logger.Start(false)); // log open, no sampler thread (sync seam)
    const std::time_t t0 = std::time(nullptr);
    REQUIRE(logger.TickOnce()); // first tick: CPU baseline only
    WriteFileText(proc / "stat", stat_b);
    REQUIRE(logger.TickOnce()); // second tick: valid CPU delta
    const std::time_t t1 = std::time(nullptr);
    logger.Stop();

    const std::vector<om::HistorySample> recs =
        om::ReadHistoryFile(dir.log_file());
    REQUIRE(recs.size() == 2);

    // Timestamps: wall clock around the ticks.
    CHECK(recs[0].timestamp_s >= static_cast<std::int64_t>(t0) - 1);
    CHECK(recs[0].timestamp_s <= static_cast<std::int64_t>(t1) + 1);
    CHECK(recs[1].timestamp_s >= recs[0].timestamp_s);

    // CPU: first tick is the -1 sentinel (delta semantics — never
    // fabricated); second tick is the real stat_a->stat_b busy%.
    CHECK(recs[0].cpu_total_pct == -1.0f);
    const om::CpuStatSample sa = om::parse_cpu_stat(stat_a);
    const om::CpuStatSample sb = om::parse_cpu_stat(stat_b);
    REQUIRE(sa.ok);
    REQUIRE(sb.ok);
    REQUIRE(sa.total.has_value());
    REQUIRE(sb.total.has_value());
    const std::optional<double> expected_cpu =
        om::cpu_busy_pct(*sa.total, *sb.total);
    REQUIRE(expected_cpu.has_value());
    // The record quantizes percentages to 2 decimals => allow 0.011 absolute.
    CHECK(std::fabs(recs[1].cpu_total_pct -
                    static_cast<float>(*expected_cpu)) < 0.011f);
    CHECK(recs[1].cpu_total_pct >= 0.0f);
    CHECK(recs[1].cpu_total_pct <= 100.0f);

    // Memory: (Total - Available) / Total, same value on both ticks.
    const double expected_mem = ExpectedMemPct(meminfo);
    CHECK(std::fabs(recs[0].mem_used_pct -
                    static_cast<float>(expected_mem)) < 0.011f);
    CHECK(std::fabs(recs[1].mem_used_pct -
                    static_cast<float>(expected_mem)) < 0.011f);

    // Core count comes from the stat snapshot.
    CHECK(recs[0].core_count == static_cast<int>(sa.cores.size()));
    CHECK(recs[1].core_count == static_cast<int>(sb.cores.size()));
}

TEST_CASE("TickOnce degrades to sentinels when collectors are unavailable") {
    TempDir dir("degrade");
    const fs::path proc = dir.path() / "proc";
    fs::create_directories(proc); // no stat, no meminfo

    om::app::HistoryLogger logger(om::ProcfsRoot(proc.string()), dir.str(),
                                  FlushEveryOption());
    REQUIRE(logger.Start(false)); // log open, no sampler thread (sync seam)
    // Even with every collector unavailable the record is appended — the
    // log proves the logger was alive; the fields stay honest (-1 / 0).
    REQUIRE(logger.TickOnce());
    REQUIRE(logger.TickOnce());
    logger.Stop();

    const std::vector<om::HistorySample> recs =
        om::ReadHistoryFile(dir.log_file());
    REQUIRE(recs.size() == 2);
    for (const om::HistorySample& r : recs) {
        CHECK(r.cpu_total_pct == -1.0f);
        CHECK(r.mem_used_pct == -1.0f);
        CHECK(r.core_count == 0);
        CHECK(r.timestamp_s > 0);
    }
}

TEST_CASE("Start/Stop lifecycle: sampler thread logs and joins cleanly") {
    TempDir dir("thread");
    const fs::path proc = dir.path() / "proc";
    fs::create_directories(proc);
    WriteFileText(proc / "stat", testutil::require_fixture("real/stat_a"));
    WriteFileText(proc / "meminfo", testutil::require_fixture("real/meminfo"));

    om::app::HistoryLogger logger(om::ProcfsRoot(proc.string()), dir.str(),
                                  FlushEveryOption(), 20 /*tick ms*/);
    CHECK_FALSE(logger.LogOpen());
    REQUIRE(logger.Start());
    CHECK(logger.LogOpen());
    REQUIRE(logger.Start()); // idempotent: still exactly one sampler
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    logger.Stop();
    CHECK_FALSE(logger.LogOpen());
    logger.Stop(); // idempotent

    const std::vector<om::HistorySample> recs =
        om::ReadHistoryFile(dir.log_file());
    // ~20 ms cadence over 150 ms => several samples; assert a sane range
    // (thread-start latency must not flake the lower bound).
    CHECK(recs.size() >= 2);
    CHECK(recs.size() <= 30);
    for (const om::HistorySample& r : recs) {
        // Memory is available from the first tick; CPU stays the -1 sentinel
        // because the fixture stat file never advances (jiffy delta == 0 =>
        // unavailable — honest, never fabricated).
        CHECK(r.mem_used_pct > -1.0f);
        CHECK(r.cpu_total_pct == -1.0f);
    }

    // Restartable after Stop.
    REQUIRE(logger.Start());
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    logger.Stop();
    CHECK_FALSE(logger.LogOpen());
    CHECK(om::ReadHistoryFile(dir.log_file()).size() >= recs.size());
}

TEST_CASE("Start fails gracefully when the log cannot be opened") {
    // /dev/null is not a directory: mkdir and the file open must both fail.
    om::app::HistoryLogger logger(om::ProcfsRoot{}, "/dev/null/om_hist_never",
                                  FlushEveryOption());
    CHECK_FALSE(logger.Start());
    CHECK_FALSE(logger.LogOpen());
    CHECK_FALSE(logger.TickOnce()); // no-op while closed
    logger.Stop();                  // safe on a never-started logger
    CHECK_FALSE(logger.LogOpen());
}

TEST_CASE("LoadHistBucketsFromDir aggregates hourly and never rewrites the log") {
    TempDir dir("load");
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    // Two records one hour apart plus a recent one: now-60 and now-3700 are
    // 3640 s apart, so they ALWAYS land in different hour buckets.
    const std::string log_text =
        std::to_string(now - 3700) + " 10.00 20.00 4\n" +
        std::to_string(now - 60) + " 30.00 40.00 4\n" +
        std::to_string(now - 30) + " 50.00 60.00 4\n";
    WriteFileText(dir.path() / "history.log", log_text);

    const std::vector<om::HistorySample> samples =
        om::ReadHistoryFile(dir.log_file());
    REQUIRE(samples.size() == 3);
    const std::vector<om::HistoryHourBucket> expected =
        om::AggregateHistoryHourly(samples, static_cast<double>(now),
                                   om::kHistoryRetentionS);
    REQUIRE(!expected.empty());

    const std::vector<om::ui::HistBucket> got =
        om::app::LoadHistBucketsFromDir(dir.str());
    REQUIRE(got.size() == expected.size());
    for (std::size_t i = 0; i < got.size(); ++i) {
        CHECK(got[i].hour_start_s == expected[i].hour_start_s);
        CHECK(got[i].cpu_avg_pct == expected[i].cpu_avg_pct);
        CHECK(got[i].mem_avg_pct == expected[i].mem_avg_pct);
        CHECK(got[i].sample_count == expected[i].sample_count);
    }
    // The two distinct hours carry the right counts.
    bool found_two_sample_hour = false;
    bool found_one_sample_hour = false;
    for (const om::ui::HistBucket& b : got) {
        if (b.sample_count == 2) found_two_sample_hour = true;
        if (b.sample_count == 1) found_one_sample_hour = true;
    }
    CHECK(found_two_sample_hour);
    CHECK(found_one_sample_hour);

    // Read-only: a UI load must never rewrite (prune) the log file.
    CHECK(ReadFileText(dir.path() / "history.log") == log_text);
    (void)om::app::LoadHistBucketsFromDir(dir.str());
    CHECK(ReadFileText(dir.path() / "history.log") == log_text);

    // Missing log => empty (the tab shows its empty state).
    TempDir empty("load_empty");
    CHECK(om::app::LoadHistBucketsFromDir(empty.str()).empty());

    // Corrupt lines are tolerated: only valid records aggregate.
    WriteFileText(dir.path() / "history.log",
                  "garbage line\n" + log_text + "1766312345 NaN x 3\n");
    const std::vector<om::ui::HistBucket> with_garbage =
        om::app::LoadHistBucketsFromDir(dir.str());
    CHECK(with_garbage.size() == got.size());
}

TEST_CASE("LoadHistBuckets degrades when the default dir has no log (host)") {
    // Host: DefaultHistoryDir resolves to /data/data/<argv0-basename>/files/
    // history, which holds no log here => empty buckets, never a crash.
    CHECK(om::app::LoadHistBuckets().empty());
}

TEST_CASE("HistoryLoggerStart/Stop singleton degrades gracefully and is idempotent") {
    // Host: the default dir cannot be opened (no /data/data layout), so the
    // singleton stays off — but every entry point must be safe to call
    // repeatedly from any thread, before and after.
    om::app::HistoryLoggerStart();
    om::app::HistoryLoggerStart();
    om::app::HistoryLoggerStop();
    om::app::HistoryLoggerStop();
    // Second cycle must behave identically (no leaked thread/state).
    om::app::HistoryLoggerStart();
    om::app::HistoryLoggerStop();
}

} // namespace TEST_SUITE
