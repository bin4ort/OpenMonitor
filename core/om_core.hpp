// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// OpenMonitor core — portable POSIX collectors for CPU and memory.
//
// Design rules (SPEC.md):
//   §4.4  Every collector takes an injectable root path (default "/proc" /
//         "/sys") so unit tests can point it at recorded fixtures. Zero
//         Android dependencies; pure C++20 + POSIX.
//   §7    Authoritative data-source table. Every reader returns
//         optional/error-typed results. A missing or unreadable node means
//         "metric unavailable" (std::nullopt / empty container) and NEVER
//         throws, crashes, or blocks other metrics.
//   §5    Sampler thread publishes immutable snapshots; history is a fixed
//         300-sample ring buffer with no allocation in the hot path.
//
// This header is the single public API for the UI/tab implementers.

#pragma once

#include <array>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cpu_idle.h"  // om::cpu_idle::IdleDeltaEngine (Sampler member); this
                       // header is self-contained (forward-declares
                       // om::ProcfsRoot), so no circular include.

namespace om {

// ---------------------------------------------------------------------------
// History capacity (SPEC §5): 300 samples = 5 minutes at a 1 s refresh.
// ---------------------------------------------------------------------------
inline constexpr std::size_t kHistoryCapacity = 300;

// Monotonic seconds from an unspecified epoch; used for snapshot timestamps
// and elapsed-time measurement. Portable (std::chrono::steady_clock).
inline double monotonic_seconds() noexcept {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------------
// Injectable roots (SPEC §4.4).
//
// The collectors read two trees: procfs (default "/proc") and sysfs (default
// "/sys"). Tests construct a ProcfsRoot pointing at a fixture directory that
// mirrors both trees (e.g. fixtures/real with fixtures/real/sys beneath it).
// ---------------------------------------------------------------------------
struct ProcfsRoot {
  std::string proc = "/proc";
  std::string sys = "/sys";

  ProcfsRoot() = default;

  // Convenience: set only the procfs root (sysfs keeps its default).
  explicit ProcfsRoot(std::string proc_path) : proc(std::move(proc_path)) {}

  ProcfsRoot(std::string proc_path, std::string sys_path)
      : proc(std::move(proc_path)), sys(std::move(sys_path)) {}

  // Join a relative node name onto a root, collapsing duplicate slashes.
  [[nodiscard]] std::string proc_path(std::string_view rel) const {
    return join(proc, rel);
  }
  [[nodiscard]] std::string sys_path(std::string_view rel) const {
    return join(sys, rel);
  }

 private:
  static std::string join(const std::string& base, std::string_view rel) {
    std::string out;
    out.reserve(base.size() + rel.size() + 1);
    out = base;
    if (!out.empty() && out.back() != '/' && !rel.empty() && rel.front() != '/') {
      out.push_back('/');
    }
    out.append(rel);
    return out;
  }
};

// ---------------------------------------------------------------------------
// CPU: raw jiffy counters (one line of /proc/stat).
// ---------------------------------------------------------------------------
struct CpuJiffies {
  std::uint64_t user = 0;
  std::uint64_t nice = 0;
  std::uint64_t system = 0;
  std::uint64_t idle = 0;
  std::uint64_t iowait = 0;
  std::uint64_t irq = 0;
  std::uint64_t softirq = 0;
  std::uint64_t steal = 0;

  // Sum of all accounted fields (guest/guest_nice are excluded: the kernel
  // already folds them into `user`, so adding them would double-count).
  [[nodiscard]] std::uint64_t total() const noexcept {
    return user + nice + system + idle + iowait + irq + softirq + steal;
  }
  // Busy = everything that is not idle or iowait.
  [[nodiscard]] std::uint64_t busy() const noexcept {
    const std::uint64_t t = total();
    const std::uint64_t id = idle + iowait;
    return (t >= id) ? (t - id) : 0;
  }
};

// A per-core sample tagged with its core id (so deltas survive hotplug /
// non-contiguous numbering).
struct CpuCoreSample {
  int core_id = -1;
  CpuJiffies times;
};

// One parsed /proc/stat snapshot (aggregate + per-core + ctxt/intr).
struct CpuStatSample {
  // True iff usable counter data was obtained (an aggregate or per-core line
  // parsed). Missing/unreadable/empty/garbage input leaves this false and the
  // fields empty — SPEC §7 "metric unavailable", never an error.
  bool ok = false;
  std::optional<CpuJiffies> total;  // aggregate "cpu" line.
  std::vector<CpuCoreSample> cores; // "cpu0..cpuN" lines, in file order.
  std::optional<std::uint64_t> ctxt;
  std::optional<std::uint64_t> intr;
};

// ---------------------------------------------------------------------------
// Memory raw structures.
// ---------------------------------------------------------------------------
struct MemInfo {
  bool ok = false;  // /proc/meminfo was readable.
  std::optional<std::uint64_t> mem_total_kb;
  std::optional<std::uint64_t> mem_free_kb;
  std::optional<std::uint64_t> mem_available_kb;
  std::optional<std::uint64_t> buffers_kb;
  std::optional<std::uint64_t> cached_kb;
  std::optional<std::uint64_t> sreclaimable_kb;
  std::optional<std::uint64_t> shmem_kb;
  std::optional<std::uint64_t> committed_as_kb;
  std::optional<std::uint64_t> swap_total_kb;
  std::optional<std::uint64_t> swap_free_kb;

  // SPEC §7 convention: used = MemTotal - MemAvailable. Unavailable when
  // either operand is missing (never fabricates a value).
  [[nodiscard]] std::optional<std::uint64_t> used_kb() const noexcept {
    if (mem_total_kb && mem_available_kb) {
      const std::uint64_t t = *mem_total_kb;
      const std::uint64_t a = *mem_available_kb;
      return (t >= a) ? (t - a) : 0;
    }
    return std::nullopt;
  }
};

struct VmStat {
  bool ok = false;
  std::optional<std::uint64_t> pgpgin;
  std::optional<std::uint64_t> pgpgout;
  std::optional<std::uint64_t> pswpin;
  std::optional<std::uint64_t> pswpout;
  std::optional<std::uint64_t> pgfault;
  std::optional<std::uint64_t> pgmajfault;
};

struct SwapEntry {
  std::string filename;
  std::string type;
  std::optional<std::uint64_t> size_kb;
  std::optional<std::uint64_t> used_kb;
  std::optional<int> priority;
};

// ---------------------------------------------------------------------------
// CPU auxiliary structures (cpufreq / thermal / loadavg).
// ---------------------------------------------------------------------------
struct CpuFreqPolicy {
  std::string policy;  // e.g. "policy0" (basename of the policy dir).
  std::vector<int> cpus;  // member core ids discovered by walking cpu*/cpufreq.
  std::optional<std::uint64_t> cur_freq_khz;
  std::optional<std::uint64_t> max_freq_khz;
  std::optional<std::uint64_t> min_freq_khz;
  std::string governor;  // empty when unreadable.
};

struct ThermalZone {
  std::string name;  // e.g. "thermal_zone0".
  std::string type;  // OEM-specific, e.g. "cpu-thermal", "x86_pkg_temp".
  std::optional<double> temp_celsius;  // temp (milli-°C) / 1000; nullopt if
                                       // unreadable.
};

struct LoadAvg {
  double l1 = 0;
  double l5 = 0;
  double l15 = 0;
  std::optional<int> running_processes;  // "2/1749" -> 2
  std::optional<int> total_processes;    // -> 1749
  std::optional<int> last_pid;
};

// ---------------------------------------------------------------------------
// Delta primitives. These are the reusable "delta machinery" — the network
// workstream will reuse counter_rate() for rx/tx byte rates.
// ---------------------------------------------------------------------------

// Busy percent between two jiffy samples, in [0,100]. Returns nullopt when the
// counters did not advance (zero interval / no ticks) or went backwards
// (counter reset). SPEC §7: unavailable, never a fabricated number.
[[nodiscard]] std::optional<double> cpu_busy_pct(const CpuJiffies& prev,
                                                 const CpuJiffies& cur) noexcept;

// Per-second rate of a monotonic counter. Returns nullopt when elapsed <= 0
// (also catches NaN) or the counter reset (cur < prev).
[[nodiscard]] std::optional<double> counter_rate(std::uint64_t prev,
                                                 std::uint64_t cur,
                                                 double elapsed_s) noexcept;

// Result of feeding a fresh /proc/stat sample into the delta engine.
struct CpuUsage {
  std::optional<double> total_busy_pct;
  // Aligned with the *current* sample's cores order; nullopt entries are
  // cores with no usable previous sample (first tick, hotplug, reset).
  std::vector<std::optional<double>> core_busy_pct;
  std::optional<double> ctxt_rate;  // context switches / second.
  std::optional<double> intr_rate;  // interrupts / second.
};

// Stateful delta engine: holds the previous /proc/stat sample and computes
// per-core + total busy% (and ctxt/intr rates) against it.
class CpuDeltaEngine {
 public:
  // Feed the current sample; returns usage derived from the previous one.
  // On the first call (no previous sample) every field is nullopt/empty but
  // the sample is still stored for the next tick.
  CpuUsage update(const CpuStatSample& cur, double elapsed_s);

  void reset() noexcept { prev_.reset(); }
  [[nodiscard]] bool has_previous() const noexcept { return prev_.has_value(); }

 private:
  std::optional<CpuStatSample> prev_;
};

// ---------------------------------------------------------------------------
// Readers. Each returns optional/empty on missing or unreadable nodes and
// never throws. `root` injects the procfs/sysfs location (SPEC §4.4).
// ---------------------------------------------------------------------------

// Parsers (exposed for testing against recorded fixtures and for advanced
// reuse). They take the raw file text and never throw.
[[nodiscard]] CpuStatSample parse_cpu_stat(std::string_view text) noexcept;
[[nodiscard]] MemInfo parse_meminfo(std::string_view text) noexcept;
[[nodiscard]] VmStat parse_vmstat(std::string_view text) noexcept;
[[nodiscard]] std::vector<SwapEntry> parse_swaps(std::string_view text) noexcept;
[[nodiscard]] std::optional<LoadAvg> parse_loadavg(std::string_view text) noexcept;
[[nodiscard]] std::optional<double> parse_uptime(std::string_view text) noexcept;

// File-backed readers (read <root>/<node> then parse).
[[nodiscard]] CpuStatSample read_cpu_stat(const ProcfsRoot& root) noexcept;
[[nodiscard]] MemInfo read_meminfo(const ProcfsRoot& root) noexcept;
[[nodiscard]] VmStat read_vmstat(const ProcfsRoot& root) noexcept;
[[nodiscard]] std::vector<SwapEntry> read_swaps(const ProcfsRoot& root) noexcept;
[[nodiscard]] std::optional<LoadAvg> read_loadavg(const ProcfsRoot& root) noexcept;
[[nodiscard]] std::optional<double> read_uptime(const ProcfsRoot& root) noexcept;

// cpufreq: walks <sys>/devices/system/cpu/cpu*/cpufreq, groups by policy
// (resolving symlinks), tolerates missing nodes. Empty when absent.
[[nodiscard]] std::vector<CpuFreqPolicy> read_cpufreq(const ProcfsRoot& root) noexcept;

// Thermal: reads <sys>/class/thermal/thermal_zone*/{type,temp}.
// read_thermal_zones returns every zone; read_thermal_cpu_soc keeps only
// zones whose type contains "cpu" or "soc" (case-insensitive, SPEC §7).
[[nodiscard]] std::vector<ThermalZone> read_thermal_zones(const ProcfsRoot& root) noexcept;
[[nodiscard]] std::vector<ThermalZone> read_thermal_cpu_soc(const ProcfsRoot& root) noexcept;
[[nodiscard]] bool thermal_type_is_cpu_soc(std::string_view type) noexcept;

// ---------------------------------------------------------------------------
// Snapshot types (immutable, published by the sampler thread — SPEC §5).
// ---------------------------------------------------------------------------
struct CpuSnapshot {
  std::optional<double> total_busy_pct;
  std::vector<std::optional<double>> core_busy_pct;  // aligned core order.
  std::vector<CpuFreqPolicy> cpufreq;
  std::vector<ThermalZone> thermal;  // cpu/soc-filtered.
  std::optional<LoadAvg> loadavg;
  std::optional<double> ctxt_rate;
  std::optional<double> intr_rate;
  std::optional<std::uint64_t> ctxt;  // raw counters (for detail views).
  std::optional<std::uint64_t> intr;
};

struct MemSnapshot {
  MemInfo info;  // includes used_kb().
  std::vector<SwapEntry> swaps;
  VmStat vmstat;
};

struct Snapshot {
  double timestamp_s = 0;  // monotonic seconds when taken.
  CpuSnapshot cpu;
  MemSnapshot mem;
  std::optional<double> uptime_s;
};

// ---------------------------------------------------------------------------
// Ring buffer (SPEC §5): fixed capacity, no allocation in the hot path.
//
// Storage is a std::array member allocated once at construction; push()
// overwrites the oldest slot in place when full and never grows the buffer.
// (Snapshot contents are producer-managed; the ring's own bookkeeping does
// not allocate.) Index 0 is the oldest retained sample, size()-1 the newest.
// ---------------------------------------------------------------------------
template <typename T, std::size_t Capacity>
class RingBuffer {
  static_assert(Capacity > 0, "RingBuffer capacity must be positive");

 public:
  using value_type = T;
  static constexpr std::size_t capacity() noexcept { return Capacity; }

  RingBuffer() noexcept = default;

  void push(const T& value) {
    buf_[write_] = value;
    advance();
  }
  void push(T&& value) {
    buf_[write_] = std::move(value);
    advance();
  }

  [[nodiscard]] std::size_t size() const noexcept { return count_; }
  [[nodiscard]] bool full() const noexcept { return count_ == Capacity; }
  [[nodiscard]] bool empty() const noexcept { return count_ == 0; }

  // i must be < size(). 0 = oldest, size()-1 = newest.
  const T& operator[](std::size_t i) const noexcept {
    assert(i < count_);
    const std::size_t start = (write_ + Capacity - count_) % Capacity;
    return buf_[(start + i) % Capacity];
  }

  const T& oldest() const noexcept {
    assert(count_ > 0);
    return (*this)[0];
  }
  const T& newest() const noexcept {
    assert(count_ > 0);
    return (*this)[count_ - 1];
  }

  // Iterate oldest -> newest.
  class const_iterator {
   public:
    using value_type = const T;
    using difference_type = std::ptrdiff_t;
    using iterator_category = std::forward_iterator_tag;

    const_iterator() noexcept = default;
    const T& operator*() const noexcept { return (*rb_)[i_]; }
    const T* operator->() const noexcept { return &(*rb_)[i_]; }
    const_iterator& operator++() noexcept {
      ++i_;
      return *this;
    }
    const_iterator operator++(int) noexcept {
      const_iterator tmp = *this;
      ++i_;
      return tmp;
    }
    bool operator==(const const_iterator& o) const noexcept {
      return rb_ == o.rb_ && i_ == o.i_;
    }
    bool operator!=(const const_iterator& o) const noexcept {
      return !(*this == o);
    }

   private:
    friend class RingBuffer;
    const_iterator(const RingBuffer* rb, std::size_t i) noexcept : rb_(rb), i_(i) {}
    const RingBuffer* rb_ = nullptr;
    std::size_t i_ = 0;
  };

  const_iterator begin() const noexcept { return const_iterator(this, 0); }
  const_iterator end() const noexcept { return const_iterator(this, count_); }

 private:
  void advance() noexcept {
    write_ = (write_ + 1) % Capacity;
    if (count_ < Capacity) ++count_;
  }

  std::array<T, Capacity> buf_{};
  std::size_t write_ = 0;
  std::size_t count_ = 0;
};

using SnapshotRing = RingBuffer<Snapshot, kHistoryCapacity>;

// ---------------------------------------------------------------------------
// Sampler: ties readers + delta engine + history together. The app's sampler
// thread calls tick() once per refresh interval; readers never block.
//
// Threading: tick() is intended to be called from a single sampler thread.
// latest()/history() references stay valid because ring storage is a stable
// std::array; a slot's contents are replaced in place on the next tick.
// ---------------------------------------------------------------------------
class Sampler {
 public:
  explicit Sampler(ProcfsRoot root = ProcfsRoot{}) : root_(std::move(root)) {}

  // Take one sample: read every node, compute deltas against the previous
  // sample, record into history, and return the new snapshot. The reference
  // points into stable ring storage: it stays bound to the same slot, whose
  // contents are refreshed in place only after a full lap
  // (kHistoryCapacity ticks). Copy what you need to keep it longer.
  // `elapsed_s` is the wall seconds since the previous tick and drives rate
  // math; pass <= 0 (or the first tick) to mark rates unavailable. Never
  // throws: unreadable nodes degrade to nullopt/empty.
  const Snapshot& tick(double elapsed_s);

  // Convenience: measure elapsed time internally from a steady clock.
  const Snapshot& tick();

  [[nodiscard]] const SnapshotRing& history() const noexcept { return history_; }

  // Newest snapshot. Valid after the first tick(); before that returns an
  // empty default snapshot (has_samples() == false).
  [[nodiscard]] const Snapshot& latest() const noexcept;

  [[nodiscard]] bool has_samples() const noexcept { return history_.size() > 0; }

  // Drop delta state (next tick reports unavailable rates) and/or history.
  // Both delta engines (jiffy + cpuidle) are reset together.
  void reset_delta() noexcept {
    cpu_engine_.reset();
    idle_engine_.reset();
  }
  void clear_history() noexcept {
    history_ = SnapshotRing{};
    latest_ptr_ = nullptr;
  }

 private:
  ProcfsRoot root_;
  CpuDeltaEngine cpu_engine_;
  // Per-core load fallback for platforms where /proc/stat's cpuN lines are
  // unreadable (Android SELinux, issue #8): cpuidle residency deltas. Fed
  // only when the jiffy engine produced no per-core data (SPEC §7 — one
  // source at a time, never mixed).
  cpu_idle::IdleDeltaEngine idle_engine_;
  SnapshotRing history_;
  // Points at the newest slot inside history_ (stable storage); null when
  // history is empty. Avoids a per-tick copy of the snapshot.
  const Snapshot* latest_ptr_ = nullptr;
  double last_tick_s_ = 0.0;
  bool have_last_tick_ = false;
};

}  // namespace om