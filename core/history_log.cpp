// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "core/history_log.h"

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <sys/stat.h>
#include <sys/types.h>

namespace om {
namespace {

constexpr std::size_t kReadChunk = 4096;

// Strict full-consume numeric field parsers: no partial acceptance ("12x",
// "nan", "inf" and overflow are all rejected — SPEC §7 honesty).
bool ParseIntField(std::string_view f, long long& out) noexcept {
    if (f.empty()) return false;
    errno = 0;
    char* end = nullptr;
    const long long v = std::strtoll(f.data(), &end, 10);
    if (end != f.data() + f.size() || errno == ERANGE) return false;
    out = v;
    return true;
}

bool ParseDoubleField(std::string_view f, double& out) noexcept {
    if (f.empty()) return false;
    errno = 0;
    char* end = nullptr;
    const double v = std::strtod(f.data(), &end);
    if (end != f.data() + f.size() || errno == ERANGE) return false;
    if (!std::isfinite(v)) return false;
    out = v;
    return true;
}

// Split into exactly four whitespace-separated fields. Leading/trailing
// whitespace is tolerated; interior runs are not (a record is four tokens,
// never three plus padding). Embedded NULs survive into the fields and are
// rejected by the full-consume parsers below.
bool SplitFour(std::string_view line, std::string_view fields[4]) noexcept {
    std::size_t pos = 0;
    for (int i = 0; i < 4; ++i) {
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
        const std::size_t start = pos;
        while (pos < line.size() && line[pos] != ' ' && line[pos] != '\t') ++pos;
        if (pos == start) return false; // missing (or trailing-only) field
        fields[static_cast<std::size_t>(i)] = line.substr(start, pos - start);
    }
    while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
    return pos == line.size(); // only whitespace may follow the fourth field
}

// One record line; returns 0 on success, -1 on formatting/write failure.
int WriteRecord(std::FILE* fp, const HistorySample& s) noexcept {
    char buf[96]; // worst case: 19-digit ts + 2x(22-char double) + cores + NUL
    const int n = std::snprintf(buf, sizeof(buf), "%lld %.2f %.2f %d\n",
                                static_cast<long long>(s.timestamp_s),
                                static_cast<double>(s.cpu_total_pct),
                                static_cast<double>(s.mem_used_pct), s.core_count);
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(buf)) return -1;
    return std::fwrite(buf, 1, static_cast<std::size_t>(n), fp) == static_cast<std::size_t>(n)
               ? 0
               : -1;
}

} // namespace

bool ParseHistoryLine(std::string_view line, HistorySample& out) noexcept {
    std::string_view fields[4];
    if (!SplitFour(line, fields)) return false;
    long long ts = 0;
    double cpu = 0.0;
    double mem = 0.0;
    long long cores = 0;
    if (!ParseIntField(fields[0], ts) || ts <= 0) return false;
    if (!ParseDoubleField(fields[1], cpu)) return false;
    if (!ParseDoubleField(fields[2], mem)) return false;
    if (!ParseIntField(fields[3], cores) || cores < 0) return false;
    out.timestamp_s = ts;
    out.cpu_total_pct = static_cast<float>(cpu);
    out.mem_used_pct = static_cast<float>(mem);
    out.core_count = static_cast<int>(cores);
    return true;
}

std::vector<HistorySample> ReadHistoryFile(const std::string& path, std::size_t* skipped_out) {
    std::vector<HistorySample> samples;
    std::size_t skipped = 0;
    // Read the whole file (bounded: ~3 MB worst case at the default tick) so
    // line splitting is exact even for binary garbage without newlines.
    std::string data;
    std::FILE* fp = std::fopen(path.c_str(), "rb");
    if (fp == nullptr) {
        if (skipped_out != nullptr) *skipped_out = 0;
        return samples;
    }
    char chunk[kReadChunk];
    std::size_t n = 0;
    while ((n = std::fread(chunk, 1, sizeof(chunk), fp)) > 0) data.append(chunk, n);
    std::fclose(fp);

    // Split on '\n'; a final line without a trailing newline still counts.
    std::size_t pos = 0;
    while (pos <= data.size()) {
        const std::size_t nl = data.find('\n', pos);
        const bool last = (nl == std::string::npos);
        const std::size_t end = last ? data.size() : nl;
        if (end > pos) { // empty lines are skipped silently below
            HistorySample s;
            if (ParseHistoryLine(std::string_view(data.data() + pos, end - pos), s)) {
                samples.push_back(s);
            } else {
                ++skipped;
            }
        } else if (!last) {
            ++skipped; // empty interior line (corruption)
        }
        if (last) break;
        pos = nl + 1;
    }
    if (skipped_out != nullptr) *skipped_out = skipped;
    return samples;
}

std::vector<HistoryHourBucket> AggregateHistoryHourly(std::span<const HistorySample> samples,
                                                      double now_s, double retention_s) {
    std::vector<HistoryHourBucket> buckets;
    if (samples.empty() || !(now_s > 0.0) || !(retention_s > 0.0)) return buckets;
    const double hour = kHistoryHourS;
    const double first_hour = std::floor((now_s - retention_s) / hour);
    const double last_hour = std::floor(now_s / hour);
    if (last_hour < first_hour) return buckets;
    const std::size_t bucket_count = static_cast<std::size_t>(last_hour - first_hour) + 1;
    buckets.resize(bucket_count);
    for (std::size_t i = 0; i < bucket_count; ++i) {
        buckets[i].hour_start_s =
            static_cast<std::int64_t>((first_hour + static_cast<double>(i)) * hour);
    }
    const double window_start = first_hour * hour;
    const double window_end = (last_hour + 1.0) * hour; // exclusive
    std::vector<double> cpu_sum(bucket_count, 0.0);
    std::vector<double> mem_sum(bucket_count, 0.0);
    std::vector<int> cpu_n(bucket_count, 0);
    std::vector<int> mem_n(bucket_count, 0);
    for (const HistorySample& s : samples) {
        const double ts = static_cast<double>(s.timestamp_s);
        if (!(ts >= window_start) || ts >= window_end) continue; // outside window
        const double h = std::floor(ts / hour);
        const std::size_t idx = static_cast<std::size_t>(h - first_hour);
        ++buckets[idx].sample_count;
        if (std::isfinite(static_cast<double>(s.cpu_total_pct)) && s.cpu_total_pct >= 0.0f) {
            cpu_sum[idx] += s.cpu_total_pct;
            ++cpu_n[idx];
        }
        if (std::isfinite(static_cast<double>(s.mem_used_pct)) && s.mem_used_pct >= 0.0f) {
            mem_sum[idx] += s.mem_used_pct;
            ++mem_n[idx];
        }
    }
    for (std::size_t i = 0; i < bucket_count; ++i) {
        if (cpu_n[i] > 0) buckets[i].cpu_avg_pct = static_cast<float>(cpu_sum[i] / cpu_n[i]);
        if (mem_n[i] > 0) buckets[i].mem_avg_pct = static_cast<float>(mem_sum[i] / mem_n[i]);
    }
    return buckets;
}

std::optional<std::string> DefaultHistoryDir(const std::string& cmdline_path) {
    std::FILE* fp = std::fopen(cmdline_path.c_str(), "rb");
    if (fp == nullptr) return std::nullopt;
    char buf[512];
    const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, fp);
    std::fclose(fp);
    if (n == 0) return std::nullopt;
    buf[n] = '\0';
    // argv[0] is the first NUL-terminated token of cmdline.
    std::string_view arg0(buf, n);
    const std::size_t z = arg0.find('\0');
    if (z != std::string_view::npos) arg0 = arg0.substr(0, z);
    if (arg0.empty()) return std::nullopt;
    // Basename: an absolute argv[0] keeps its final component; Android app
    // processes get the bare package name.
    const std::size_t slash = arg0.find_last_of('/');
    std::string_view name = (slash == std::string_view::npos) ? arg0 : arg0.substr(slash + 1);
    // Multi-process entries appear as "<pkg>:<tag>" — the data directory is
    // still the bare package's.
    const std::size_t colon = name.find(':');
    if (colon != std::string_view::npos) name = name.substr(0, colon);
    if (name.empty()) return std::nullopt;
    return std::string("/data/data/") + std::string(name) + "/files/history";
}

std::string HistoryLog::LinePath(const std::string& dir) { return dir + "/history.log"; }

HistoryLog::~HistoryLog() { Close(); }

bool HistoryLog::IsOpen() const {
    std::lock_guard<std::mutex> lk(mu_);
    return fp_ != nullptr;
}

std::string HistoryLog::path() const {
    std::lock_guard<std::mutex> lk(mu_);
    return path_;
}

bool HistoryLog::Open(const std::string& dir, const HistoryLogOptions& opts) {
    std::lock_guard<std::mutex> lk(mu_);
    CloseLocked(); // idempotent: replace any previous session
    opts_ = opts;
    path_ = LinePath(dir);
    // Ensure the directory exists (single level; the platform guarantees the
    // app's files/ parent, tests create it explicitly).
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) return false;
    // Prune: drop expired and malformed records. Rewrite (tmp + rename) only
    // when something is actually dropped, so a clean log is never touched.
    std::size_t skipped = 0;
    const std::vector<HistorySample> existing = ReadHistoryFile(path_, &skipped);
    const double now = static_cast<double>(std::time(nullptr));
    const double cutoff = now - opts.retention_seconds;
    std::vector<const HistorySample*> kept;
    kept.reserve(existing.size());
    for (const HistorySample& s : existing) {
        if (static_cast<double>(s.timestamp_s) >= cutoff) kept.push_back(&s);
    }
    if (skipped > 0 || kept.size() != existing.size()) {
        const std::string tmp = path_ + ".tmp";
        std::FILE* tmp_fp = std::fopen(tmp.c_str(), "wb");
        if (tmp_fp == nullptr) return false;
        bool ok = true;
        for (const HistorySample* s : kept) {
            if (WriteRecord(tmp_fp, *s) != 0) {
                ok = false;
                break;
            }
        }
        if (ok && std::fflush(tmp_fp) != 0) ok = false;
        std::fclose(tmp_fp);
        if (!ok || std::rename(tmp.c_str(), path_.c_str()) != 0) {
            std::remove(tmp.c_str());
            return false;
        }
    }
    fp_ = std::fopen(path_.c_str(), "ab");
    if (fp_ == nullptr) return false;
    buffer_.clear();
    last_flush_ = std::chrono::steady_clock::now();
    return true;
}

void HistoryLog::Close() {
    std::lock_guard<std::mutex> lk(mu_);
    CloseLocked();
}

void HistoryLog::CloseLocked() noexcept {
    if (fp_ != nullptr) {
        FlushLocked();
        std::fclose(fp_);
        fp_ = nullptr;
    }
}

void HistoryLog::Flush() {
    std::lock_guard<std::mutex> lk(mu_);
    FlushLocked();
}

void HistoryLog::FlushLocked() noexcept {
    if (fp_ == nullptr || buffer_.empty()) return;
    bool ok = true;
    for (const HistorySample& s : buffer_) {
        if (WriteRecord(fp_, s) != 0) {
            ok = false;
            break;
        }
    }
    if (ok) std::fflush(fp_);
    // A failed batch is dropped, never duplicated or retried in place: the
    // log degrades rather than crashing or fabricating (SPEC §7). A partial
    // line left by a mid-write failure self-heals at the next Open().
    buffer_.clear();
    last_flush_ = std::chrono::steady_clock::now();
}

void HistoryLog::Append(HistorySample sample) {
    // Sanitize non-finite metrics to the sentinel (they would not survive a
    // parse round-trip anyway).
    if (!std::isfinite(sample.cpu_total_pct)) sample.cpu_total_pct = -1.0f;
    if (!std::isfinite(sample.mem_used_pct)) sample.mem_used_pct = -1.0f;
    if (sample.core_count < 0) sample.core_count = 0;
    std::lock_guard<std::mutex> lk(mu_);
    if (fp_ == nullptr) return; // closed: degrade to a no-op
    buffer_.push_back(sample);
    const bool count_trigger =
        opts_.flush_sample_count > 0 && static_cast<int>(buffer_.size()) >= opts_.flush_sample_count;
    const bool time_trigger = opts_.flush_seconds <= 0.0 ||
                              std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                                            last_flush_)
                                          .count() >= opts_.flush_seconds;
    if (count_trigger || time_trigger) FlushLocked();
}

std::vector<HistorySample> HistoryLog::ReadAll() {
    std::lock_guard<std::mutex> lk(mu_);
    if (fp_ != nullptr) FlushLocked(); // persist pending samples before reading
    std::size_t skipped = 0;
    const std::vector<HistorySample> samples = ReadHistoryFile(path_, &skipped);
    skipped_ = skipped;
    return samples;
}

std::vector<HistoryHourBucket> HistoryLog::HourlyBuckets(double now_s) {
    const std::vector<HistorySample> samples = ReadAll();
    return AggregateHistoryHourly(samples, now_s, opts_.retention_seconds);
}

std::size_t HistoryLog::skipped_lines() const {
    std::lock_guard<std::mutex> lk(mu_);
    return skipped_;
}

} // namespace om