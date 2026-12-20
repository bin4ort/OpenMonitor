// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// HistoryLog tests (core/history_log.h): the 7-day persistence layer for
// issue #15. Covers the strict/corruption-tolerant line parser, the
// append/flush lifecycle (batch-count and batch-time triggers), prune-on-open
// self-healing, hourly aggregation (fixed 169-bucket window, gap buckets,
// out-of-window rejection), the injectable cmdline -> default-dir resolver,
// concurrent appends, and the degrade-not-crash failure paths (SPEC §7).

#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/history_log.h"

namespace fs = std::filesystem;
using om::HistoryHourBucket;
using om::HistoryLog;
using om::HistoryLogOptions;
using om::HistorySample;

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

std::size_t CountLines(std::string_view s) {
    std::size_t n = 0;
    for (const char c : s) {
        if (c == '\n') ++n;
    }
    return n;
}

// Self-cleaning temp directory (same pattern as test_core_data_source).
class TempDir {
public:
    explicit TempDir(std::string tag) {
        static std::atomic<unsigned> counter{0};
        const unsigned id = counter.fetch_add(1);
        dir_ = fs::temp_directory_path() / ("om_history_test_" + tag + "_" + std::to_string(id));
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
    std::string log_file() const { return HistoryLog::LinePath(dir_.string()); }

private:
    fs::path dir_;
};

HistorySample MakeSample(std::int64_t ts, float cpu, float mem, int cores) {
    HistorySample s;
    s.timestamp_s = ts;
    s.cpu_total_pct = cpu;
    s.mem_used_pct = mem;
    s.core_count = cores;
    return s;
}

} // namespace

TEST_SUITE("history_log") {

TEST_CASE("ParseHistoryLine accepts well-formed records") {
    HistorySample s;
    REQUIRE(om::ParseHistoryLine("1766312345 12.34 56.78 8", s));
    CHECK(s.timestamp_s == 1766312345);
    CHECK(s.cpu_total_pct == doctest::Approx(12.34).epsilon(0.001));
    CHECK(s.mem_used_pct == doctest::Approx(56.78).epsilon(0.001));
    CHECK(s.core_count == 8);

    // Sentinels and extremes round-trip through the parser.
    REQUIRE(om::ParseHistoryLine("1 -1.00 -1.00 0", s));
    CHECK(s.cpu_total_pct == doctest::Approx(-1.0f));
    CHECK(s.mem_used_pct == doctest::Approx(-1.0f));
    CHECK(s.core_count == 0);
    REQUIRE(om::ParseHistoryLine("9223372036854775807 100.00 0.00 255", s));
    CHECK(s.timestamp_s == 9223372036854775807LL);
    CHECK(s.core_count == 255);
    REQUIRE(om::ParseHistoryLine("1766312345 0.01 99.99 4", s));
    CHECK(s.cpu_total_pct == doctest::Approx(0.01).epsilon(0.01));
    CHECK(s.mem_used_pct == doctest::Approx(99.99).epsilon(0.001));

    // Tabs between fields are tolerated (the writer emits spaces).
    REQUIRE(om::ParseHistoryLine("1766312345\t12.34 56.78 8", s));
    // Leading/trailing whitespace is tolerated.
    REQUIRE(om::ParseHistoryLine("  1766312345 12.34 56.78 8  ", s));
}

TEST_CASE("ParseHistoryLine rejects malformed records") {
    HistorySample s = MakeSample(42, 1.0f, 2.0f, 3); // must stay untouched on failure
    // NOTE: string_view (not const char*) so the embedded-NUL entry keeps its
    // full length; a const char* would be truncated at the NUL by strlen and
    // would silently degrade into a valid line.
    static const std::string_view kBad[] = {
        "",                          // empty
        " ",                         // whitespace only
        "1766312345",                // 1 field
        "1766312345 12.34",          // 2 fields
        "1766312345 12.34 56.78",    // 3 fields
        "1766312345 12.34 56.78 8 9", // 5 fields
        "abc 12.34 56.78 8",         // non-numeric ts
        "1766312345 x 56.78 8",      // non-numeric cpu
        "1766312345 12.34 y 8",      // non-numeric mem
        "1766312345 12.34 56.78 z",  // non-numeric cores
        "1766312345 nan 56.78 8",    // nan
        "1766312345 inf 56.78 8",    // inf
        "1766312345 -nan 56.78 8",   // -nan
        "0 12.34 56.78 8",           // ts <= 0
        "-5 12.34 56.78 8",          // negative ts
        "1766312345 12.34 56.78 -1", // negative cores
        "1766312345 12.34x 56.78 8", // trailing garbage in a field
        "1766312345 12.34 56.78 8x", // trailing garbage after last field
        "1766312345 12.34 56.78 8 extra", // extra fields
        "1766312345 12.34 56.78 ",  // only 3 fields + padding
        "99999999999999999999 1 2 3", // ts overflow
        std::string_view("1766312345 12.34 56.78 8\0junk", 29), // embedded NUL
    };
    for (const std::string_view bad : kBad) {
        // std::string wrapper: this doctest version stringifies a bare
        // const char* variable as "1" instead of its contents.
        INFO("malformed line: ", std::string(bad));
        CHECK_FALSE(om::ParseHistoryLine(bad, s));
        // `out` is untouched on failure.
        CHECK(s.timestamp_s == 42);
        CHECK(s.cpu_total_pct == doctest::Approx(1.0f));
        CHECK(s.mem_used_pct == doctest::Approx(2.0f));
        CHECK(s.core_count == 3);
    }
}

TEST_CASE("Open creates the directory and log file; lifecycle flags track state") {
    TempDir base("open");
    const std::string dir = (base.path() / "hist").string();
    HistoryLog log;
    CHECK_FALSE(log.IsOpen());
    CHECK(log.path().empty());
    REQUIRE(log.Open(dir));
    CHECK(log.IsOpen());
    CHECK(log.path() == HistoryLog::LinePath(dir));
    CHECK(fs::is_directory(dir));
    log.Append(MakeSample(1766312345, 10.0f, 20.0f, 4));
    log.Flush();
    log.Close();
    CHECK_FALSE(log.IsOpen());
    CHECK(CountLines(ReadFileText(base.path() / "hist" / "history.log")) == 1);
}

TEST_CASE("Open fails cleanly on an unusable directory; ops degrade to no-ops") {
    TempDir base("faildir");
    WriteFileText(base.path() / "afile", "x"); // regular file where a dir is needed
    const std::string dir = (base.path() / "afile" / "hist").string();
    HistoryLog log;
    CHECK_FALSE(log.Open(dir));
    CHECK_FALSE(log.IsOpen());
    // Every operation degrades silently (SPEC §7), never crashes.
    log.Append(MakeSample(1, 1.0f, 1.0f, 1));
    log.Flush();
    CHECK(log.ReadAll().empty());
    CHECK(log.HourlyBuckets(1766312400.0).empty());
    log.Close(); // idempotent on a closed log
    log.Close();
}

TEST_CASE("Append/Flush/Close round-trips samples with sentinel fidelity") {
    TempDir base("roundtrip");
    {
        HistoryLog log;
        REQUIRE(log.Open(base.str()));
        log.Append(MakeSample(1766312340, 12.34f, 56.78f, 8));
        log.Append(MakeSample(1766312345, -1.0f, 56.78f, 8)); // cpu unavailable
        log.Append(MakeSample(1766312350, 12.34f, -1.0f, 0)); // mem unavailable, no cores
        log.Append(MakeSample(1766312355, 0.0f, 0.0f, 4));
        log.Close(); // Close flushes
    }
    const std::vector<HistorySample> samples = om::ReadHistoryFile(base.log_file());
    REQUIRE(samples.size() == 4);
    CHECK(samples[0].timestamp_s == 1766312340);
    CHECK(samples[0].cpu_total_pct == doctest::Approx(12.34f).epsilon(0.001));
    CHECK(samples[1].cpu_total_pct == doctest::Approx(-1.0f));
    CHECK(samples[2].mem_used_pct == doctest::Approx(-1.0f));
    CHECK(samples[2].core_count == 0);
    CHECK(samples[3].cpu_total_pct == doctest::Approx(0.0f));
    CHECK(CountLines(ReadFileText(base.path() / "history.log")) == 4);
}

TEST_CASE("two-decimal precision survives write+parse") {
    TempDir base("precision");
    {
        HistoryLog log;
        REQUIRE(log.Open(base.str()));
        // Values that need rounding: written with %.2f, read back within half
        // a last-digit step.
        log.Append(MakeSample(1766312340, 12.345f, 56.785f, 8));
        log.Append(MakeSample(1766312345, 0.004f, 99.995f, 8));
        log.Close();
    }
    const std::vector<HistorySample> samples = om::ReadHistoryFile(base.log_file());
    REQUIRE(samples.size() == 2);
    CHECK(std::abs(samples[0].cpu_total_pct - 12.345f) < 0.006f);
    CHECK(std::abs(samples[0].mem_used_pct - 56.785f) < 0.006f);
    CHECK(std::abs(samples[1].cpu_total_pct - 0.004f) < 0.006f);
    CHECK(std::abs(samples[1].mem_used_pct - 99.995f) < 0.006f);
}

TEST_CASE("batch-count trigger buffers until flush_sample_count") {
    TempDir base("batch");
    HistoryLogOptions opts;
    opts.flush_sample_count = 3;
    opts.flush_seconds = 3600.0; // time trigger far away
    HistoryLog log;
    REQUIRE(log.Open(base.str(), opts));
    log.Append(MakeSample(1, 10.0f, 20.0f, 4));
    log.Append(MakeSample(2, 11.0f, 21.0f, 4));
    CHECK(CountLines(ReadFileText(base.path() / "history.log")) == 0); // still buffered
    log.Append(MakeSample(3, 12.0f, 22.0f, 4)); // third sample triggers the flush
    CHECK(CountLines(ReadFileText(base.path() / "history.log")) == 3);
    log.Flush(); // nothing pending
    CHECK(CountLines(ReadFileText(base.path() / "history.log")) == 3);
    log.Close();
}

TEST_CASE("flush_seconds <= 0 flushes every Append") {
    TempDir base("flush0");
    HistoryLogOptions opts;
    opts.flush_sample_count = 1000;
    opts.flush_seconds = 0.0;
    HistoryLog log;
    REQUIRE(log.Open(base.str(), opts));
    for (std::int64_t i = 0; i < 5; ++i) {
        log.Append(MakeSample(1766312340 + i, 10.0f, 20.0f, 4));
        CHECK(CountLines(ReadFileText(base.path() / "history.log")) ==
              static_cast<std::size_t>(i + 1));
    }
    log.Close();
}

TEST_CASE("Close flushes pending samples below every trigger") {
    TempDir base("closeflush");
    HistoryLogOptions opts;
    opts.flush_sample_count = 100;
    opts.flush_seconds = 3600.0;
    HistoryLog log;
    REQUIRE(log.Open(base.str(), opts));
    log.Append(MakeSample(1, 10.0f, 20.0f, 4));
    log.Append(MakeSample(2, 11.0f, 21.0f, 4));
    CHECK(CountLines(ReadFileText(base.path() / "history.log")) == 0);
    log.Close();
    CHECK(CountLines(ReadFileText(base.path() / "history.log")) == 2);
}

TEST_CASE("Open prunes expired records and rewrites the file") {
    TempDir base("prune");
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    const std::int64_t expired = now - 8 * 86400; // 8 days: beyond any retention
    const std::int64_t fresh = now - 60;
    WriteFileText(base.path() / "history.log",
                  std::to_string(expired) + " 10.00 20.00 4\n" +
                      std::to_string(expired + 1) + " 30.00 40.00 4\n" +
                      std::to_string(fresh) + " 50.00 60.00 4\n");
    HistoryLog log;
    REQUIRE(log.Open(base.str()));
    const std::vector<HistorySample> samples = log.ReadAll();
    REQUIRE(samples.size() == 1);
    CHECK(samples[0].timestamp_s == fresh);
    // The rewrite actually happened: only the kept record remains.
    CHECK(ReadFileText(base.path() / "history.log") ==
          std::to_string(fresh) + " 50.00 60.00 4\n");
    log.Close();
}

TEST_CASE("Open drops malformed lines during the prune rewrite") {
    TempDir base("prunebad");
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    WriteFileText(base.path() / "history.log",
                  std::string("garbage line\n") +
                      std::string("1766312345 12.34x 56.78 8\n") +
                      std::to_string(now - 60) + " 50.00 60.00 4\n");
    HistoryLog log;
    REQUIRE(log.Open(base.str()));
    const std::vector<HistorySample> samples = log.ReadAll();
    REQUIRE(samples.size() == 1);
    CHECK(samples[0].timestamp_s == now - 60);
    CHECK(CountLines(ReadFileText(base.path() / "history.log")) == 1); // self-healed
    log.Close();
}

TEST_CASE("Open leaves a clean file untouched (no rewrite)") {
    TempDir base("clean");
    // Parses fine but would NOT survive normalization byte-for-byte (tab +
    // 1-decimal cpu): if Open rewrote, the tab would be gone.
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    const std::string original = std::to_string(now - 60) + "\t12.3 56.78 4\n" +
                                 std::to_string(now - 30) + " 1.00 2.00 8\n";
    WriteFileText(base.path() / "history.log", original);
    {
        HistoryLog log;
        REQUIRE(log.Open(base.str()));
        log.Close();
    }
    CHECK(ReadFileText(base.path() / "history.log") == original);
}

TEST_CASE("ReadAll skips malformed lines and counts them") {
    TempDir base("skipcount");
    HistoryLog log;
    REQUIRE(log.Open(base.str()));
    // Written directly behind the log's back (bypasses the writer's format).
    // Explicit length: the embedded NUL must survive (a bare literal would be
    // truncated by strlen into a valid line).
    const std::string content =
        std::string("1766312340 10.00 20.00 4\n"
                    "bad\n"
                    "1766312345 12.00 22.00 4\n"
                    "1766312350 x 24.00 4\n"
                    "1766312355 14.00 26.00 4\n") +
        std::string("1766312360 16.00 28.00 4\0corrupt\n", 33);
    WriteFileText(base.path() / "history.log", content);
    const std::vector<HistorySample> samples = log.ReadAll();
    REQUIRE(samples.size() == 3); // the NUL-corrupted last line is rejected too
    CHECK(samples[0].timestamp_s == 1766312340);
    CHECK(samples[2].timestamp_s == 1766312355);
    CHECK(log.skipped_lines() == 3);
    // Free function with an explicit skipped counter agrees.
    std::size_t skipped = 99;
    const std::vector<HistorySample> direct =
        om::ReadHistoryFile(base.log_file(), &skipped);
    CHECK(direct.size() == 3);
    CHECK(skipped == 3);
    log.Close();
}

TEST_CASE("ReadAll on missing/never-opened logs is empty, not an error") {
    HistoryLog log; // never opened
    CHECK(log.ReadAll().empty());
    CHECK(log.HourlyBuckets(1766312400.0).empty());
    std::size_t skipped = 99;
    CHECK(om::ReadHistoryFile("/nonexistent/nope/history.log", &skipped).empty());
    CHECK(skipped == 0);
}

TEST_CASE("all-garbage file yields empty samples with a skipped count") {
    TempDir base("allbad");
    // Explicit length keeps the binary line intact (strlen would truncate).
    const std::string content =
        std::string("nope\n") + std::string("\0\1\2\n", 4) + ",,, ,,,\n";
    WriteFileText(base.path() / "history.log", content);
    std::size_t skipped = 0;
    const std::vector<HistorySample> samples = om::ReadHistoryFile(base.log_file(), &skipped);
    CHECK(samples.empty());
    CHECK(skipped == 3);
}

TEST_CASE("Append sanitizes non-finite metrics to the sentinel") {
    TempDir base("sanitize");
    {
        HistoryLog log;
        REQUIRE(log.Open(base.str()));
        log.Append(MakeSample(1766312340, std::numeric_limits<float>::quiet_NaN(),
                              std::numeric_limits<float>::infinity(), 4));
        log.Append(MakeSample(1766312345, -std::numeric_limits<float>::infinity(),
                              std::numeric_limits<float>::quiet_NaN(), -3));
        log.Close();
    }
    const std::vector<HistorySample> samples = om::ReadHistoryFile(base.log_file());
    REQUIRE(samples.size() == 2);
    CHECK(samples[0].cpu_total_pct == doctest::Approx(-1.0f));
    CHECK(samples[0].mem_used_pct == doctest::Approx(-1.0f));
    CHECK(samples[1].cpu_total_pct == doctest::Approx(-1.0f));
    CHECK(samples[1].mem_used_pct == doctest::Approx(-1.0f));
    CHECK(samples[1].core_count == 0); // negative core count clamped
    // Raw file carries the sentinel, not "nan"/"inf".
    const std::string raw = ReadFileText(base.path() / "history.log");
    CHECK(raw.find("nan") == std::string::npos);
    CHECK(raw.find("inf") == std::string::npos);
}

TEST_CASE("AggregateHistoryHourly: empty input gives empty output") {
    CHECK(om::AggregateHistoryHourly({}, 1766312400.0, om::kHistoryRetentionS).empty());
}

TEST_CASE("AggregateHistoryHourly: fixed window, averages, gap buckets, bounds") {
    // 1766304000 is an exact hour boundary (divisible by 3600).
    const double now = 1766304000.0;
    const std::vector<HistorySample> samples = {
        MakeSample(static_cast<std::int64_t>(now) - 60, 10.0f, 40.0f, 4),
        MakeSample(static_cast<std::int64_t>(now) - 30, 20.0f, 50.0f, 4),
        MakeSample(static_cast<std::int64_t>(now), 30.0f, 60.0f, 4), // now, in-window
        MakeSample(static_cast<std::int64_t>(now) - 3660, 50.0f, -1.0f, 4), // prev hour
        MakeSample(static_cast<std::int64_t>(now) - 7260, -1.0f, -1.0f, 0), // 2h ago: gap
        MakeSample(static_cast<std::int64_t>(now) - 8 * 86400, 99.0f, 99.0f, 4), // outside
        MakeSample(static_cast<std::int64_t>(now) + 86400, 99.0f, 99.0f, 4), // future
    };
    const std::vector<HistoryHourBucket> buckets =
        om::AggregateHistoryHourly(samples, now, om::kHistoryRetentionS);
    REQUIRE(buckets.size() == 169); // 168h window + the current hour bucket

    // now sits exactly on an hour boundary: [now, now+3600) is the current
    // bucket (index 168); now-60 and now-30 fall into the previous one.
    CHECK(buckets[168].hour_start_s == static_cast<std::int64_t>(now));
    CHECK(buckets[168].cpu_avg_pct == doctest::Approx(30.0f));
    CHECK(buckets[168].mem_avg_pct == doctest::Approx(60.0f));
    CHECK(buckets[168].sample_count == 1);
    // Previous hour (index 167): the two sub-boundary samples.
    CHECK(buckets[167].hour_start_s == static_cast<std::int64_t>(now) - 3600);
    CHECK(buckets[167].cpu_avg_pct == doctest::Approx(15.0f));
    CHECK(buckets[167].mem_avg_pct == doctest::Approx(45.0f));
    CHECK(buckets[167].sample_count == 2);
    // Two hours ago (index 166): cpu valid, mem is the -1 sentinel -> excluded.
    CHECK(buckets[166].cpu_avg_pct == doctest::Approx(50.0f));
    CHECK(buckets[166].mem_avg_pct == doctest::Approx(-1.0f));
    CHECK(buckets[166].sample_count == 1);
    // Three hours ago (index 165): counted but no valid metric -> gap bucket.
    CHECK(buckets[165].cpu_avg_pct == doctest::Approx(-1.0f));
    CHECK(buckets[165].mem_avg_pct == doctest::Approx(-1.0f));
    CHECK(buckets[165].sample_count == 1);
    // Everything else: untouched gaps.
    for (std::size_t i = 0; i < 165; ++i) {
        CHECK(buckets[i].cpu_avg_pct == doctest::Approx(-1.0f));
        CHECK(buckets[i].mem_avg_pct == doctest::Approx(-1.0f));
        CHECK(buckets[i].sample_count == 0);
    }
    // Window edges: first bucket starts exactly at now - retention.
    CHECK(buckets[0].hour_start_s == static_cast<std::int64_t>(now - om::kHistoryRetentionS));
    // Hour starts are consecutive hour boundaries.
    for (std::size_t i = 1; i < buckets.size(); ++i) {
        CHECK(buckets[i].hour_start_s == buckets[i - 1].hour_start_s + 3600);
    }
}

TEST_CASE("AggregateHistoryHourly: partial-hour window still spans 168 buckets") {
    // now mid-hour: the window covers 168 full buckets + the partial current
    // hour -> still 169 buckets total.
    const double now = 1766304000.0 + 1800.0;
    const std::vector<HistorySample> samples = {
        MakeSample(static_cast<std::int64_t>(now) - 100, 25.0f, 75.0f, 8),
    };
    const std::vector<HistoryHourBucket> buckets =
        om::AggregateHistoryHourly(samples, now, om::kHistoryRetentionS);
    REQUIRE(buckets.size() == 169);
    CHECK(buckets[168].hour_start_s == 1766304000); // current hour boundary
    CHECK(buckets[168].cpu_avg_pct == doctest::Approx(25.0f));
    CHECK(buckets[168].sample_count == 1);
}

TEST_CASE("HourlyBuckets agrees with manual aggregation over the same samples") {
    TempDir base("hourly");
    HistoryLog log;
    REQUIRE(log.Open(base.str()));
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    const std::int64_t cur_hour = (now / 3600) * 3600;
    log.Append(MakeSample(cur_hour + 60, 10.0f, 20.0f, 4));
    log.Append(MakeSample(cur_hour + 120, 30.0f, 40.0f, 4));
    log.Append(MakeSample(cur_hour - 3600 + 60, 50.0f, -1.0f, 4));
    const double now_d = static_cast<double>(now) + 0.5;
    const std::vector<HistoryHourBucket> got = log.HourlyBuckets(now_d);
    const std::vector<HistorySample> all = log.ReadAll();
    const std::vector<HistoryHourBucket> want =
        om::AggregateHistoryHourly(all, now_d, om::kHistoryRetentionS);
    REQUIRE(got.size() == want.size());
    REQUIRE(got.size() == 169);
    for (std::size_t i = 0; i < got.size(); ++i) {
        CHECK(got[i].hour_start_s == want[i].hour_start_s);
        CHECK(got[i].sample_count == want[i].sample_count);
        CHECK(got[i].cpu_avg_pct == doctest::Approx(want[i].cpu_avg_pct));
        CHECK(got[i].mem_avg_pct == doctest::Approx(want[i].mem_avg_pct));
    }
    // Sanity: the current-hour bucket holds the two fresh samples.
    CHECK(got[168].sample_count == 2);
    CHECK(got[168].cpu_avg_pct == doctest::Approx(20.0f));
    CHECK(got[168].mem_avg_pct == doctest::Approx(30.0f));
    log.Close();
}

TEST_CASE("DefaultHistoryDir resolves package names from injectable cmdlines") {
    TempDir base("cmdline");
    const std::string p1 = (base.path() / "cmd1").string();
    const std::string p2 = (base.path() / "cmd2").string();
    const std::string p3 = (base.path() / "cmd3").string();
    const std::string p4 = (base.path() / "cmd4").string();
    const std::string p5 = (base.path() / "cmd5").string();
    const std::string p6 = (base.path() / "cmd6").string();

    // Typical Android app process: argv[0] == package name.
    WriteFileText(p1, std::string("org.openmonitor\0", 16));
    {
        const auto dir = om::DefaultHistoryDir(p1);
        REQUIRE(dir.has_value());
        CHECK(*dir == "/data/data/org.openmonitor/files/history");
    }
    // Full-path argv[0]: the final component wins (defensive path only —
    // Android app processes get the bare package name as in the case above).
    WriteFileText(p2, std::string("/data/app/~~abc==/org.openmonitor/base.apk\0"));
    {
        const auto dir = om::DefaultHistoryDir(p2);
        REQUIRE(dir.has_value());
        CHECK(*dir == "/data/data/base.apk/files/history");
    }
    // Multi-process tag is stripped.
    WriteFileText(p3, std::string("org.openmonitor:proc\0"));
    {
        const auto dir = om::DefaultHistoryDir(p3);
        REQUIRE(dir.has_value());
        CHECK(*dir == "/data/data/org.openmonitor/files/history");
    }
    // Empty cmdline file -> nullopt (caller degrades).
    WriteFileText(p4, "");
    CHECK_FALSE(om::DefaultHistoryDir(p4).has_value());
    // Missing file -> nullopt.
    CHECK_FALSE(om::DefaultHistoryDir((base.path() / "missing").string()).has_value());
    // Pathological argv[0] (root only) -> nullopt.
    WriteFileText(p5, std::string("/\0", 2));
    CHECK_FALSE(om::DefaultHistoryDir(p5).has_value());
    // Args after argv[0] are ignored.
    WriteFileText(p6, std::string("org.openmonitor\0--fg\0", 21));
    {
        const auto dir = om::DefaultHistoryDir(p6);
        REQUIRE(dir.has_value());
        CHECK(*dir == "/data/data/org.openmonitor/files/history");
    }
}

TEST_CASE("concurrent Appends from 4 threads land every record exactly once") {
    TempDir base("concurrent");
    HistoryLog log;
    REQUIRE(log.Open(base.str()));
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&log, t] {
            for (int i = 0; i < 250; ++i) {
                log.Append(MakeSample(1766312000 + t * 1000 + i, static_cast<float>(t), 50.0f, 8));
            }
        });
    }
    for (std::thread& th : threads) th.join();
    log.Close();
    const std::vector<HistorySample> samples = log.ReadAll(); // path_ survives Close
    CHECK(samples.size() == 1000);
    CHECK(CountLines(ReadFileText(base.path() / "history.log")) == 1000);
    // Every timestamp present exactly once (no loss, no duplicates).
    std::vector<bool> seen(4000, false);
    for (const HistorySample& s : samples) {
        REQUIRE(s.timestamp_s >= 1766312000);
        REQUIRE(s.timestamp_s < 1766316000);
        seen[static_cast<std::size_t>(s.timestamp_s - 1766312000)] = true;
    }
    std::size_t marked = 0;
    for (const bool b : seen) {
        if (b) ++marked;
    }
    CHECK(marked == 1000);
}

TEST_CASE("destructor closes and flushes an abandoned log") {
    TempDir base("dtor");
    {
        HistoryLog log;
        REQUIRE(log.Open(base.str())); // default options: batch trigger at 12
        log.Append(MakeSample(1766312340, 10.0f, 20.0f, 4));
        // No explicit Close/Flush: the destructor must persist.
    }
    CHECK(CountLines(ReadFileText(base.path() / "history.log")) == 1);
}

} // namespace history_log
