// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// CoreDataSource implementation — see app/core_data_source.h for the
// architecture contract. This file owns the sampler thread, the thread-local
// per-frame view latch, and the mapping of one sampling cycle (om::Sampler
// snapshot + net + proc collectors) onto the frozen om::ui::IDataSource
// shapes. Degradation rule (SPEC §7): every unavailable collector value is
// mapped onto the interface conventions (negative floats / empty spans /
// empty string_views); nothing is ever fabricated.

#include "app/core_data_source.h"

#include <algorithm>
#include <climits>
#include <cstddef>
#include <utility>

#include "core/cpufreq.h"

#if defined(__ANDROID__)
// Issue #8 diagnostics (feat/cpu-diag): this TU is textually included by the
// host test suite, so every Android log call stays behind __ANDROID__.
#include <cerrno>
#include <cstdio>
#include <cstring>

#include <android/log.h>
constexpr const char* kDiagTag = "OpenMonitor";

// Issue #8 fix-proposal groundwork: one-shot map (first tick) of which
// system-wide CPU data sources the app context can actually read on this
// platform — the /proc/stat denial is platform SELinux policy, so the fix
// proposal needs to know what IS reachable from untrusted_app.
void DiagLogCandidateSources() {
  static const char* const kPaths[] = {
      "/proc/stat",
      "/proc/vmstat",
      "/proc/uptime",
      "/proc/pressure/cpu",
      "/proc/pressure/memory",
      "/proc/self/stat",
      "/sys/devices/system/cpu/cpu0/cpufreq/stats/time_in_state",
      "/sys/devices/system/cpu/cpu0/cpufreq/stats/total_trans",
      "/sys/devices/system/cpu/online",
  };
  for (const char* p : kPaths) {
    errno = 0;
    FILE* f = std::fopen(p, "r");
    if (f == nullptr) {
      __android_log_print(ANDROID_LOG_WARN, kDiagTag,
                          "diag: candidate %s: fopen errno=%d", p, errno);
      continue;
    }
    char buf[256];
    errno = 0;
    const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    const int read_errno = errno;
    buf[n] = '\0';
    if (char* nl = std::strchr(buf, '\n')) *nl = '\0';
    std::fclose(f);
    __android_log_print(
        ANDROID_LOG_WARN, kDiagTag,
        "diag: candidate %s: bytes_read=%zu read_errno=%d first=[%s]", p, n,
        read_errno, buf);
  }
}
#endif

namespace om::app {

namespace {

// Per-thread latch of the publication this thread is rendering. Holding the
// shared_ptr pins the Published object, so the string_views/spans returned
// by the getters can never dangle — not even while the sampler thread
// publishes newer cycles or another thread re-latches. The latch is replaced
// only by this thread's own Update()/TickOnce() (or lazily on the first
// getter call on this thread). The generation field guards against a stale
// latch from a *previous* CoreDataSource instance on the same thread: a
// mismatch re-latches from this instance's own publication. See the header
// comment for the full contract.
struct FrameLatch {
  std::uint64_t gen = 0;  // instance generation; 0 = empty
  std::shared_ptr<const Published> pub;
};
thread_local FrameLatch t_frame_latch;

// Monotonic instance generations (never 0) — see CoreDataSource::instance_gen_.
std::atomic<std::uint64_t> g_next_instance_gen{0};

// Refresh-interval clamp, matching OmUiRedrawDelayMs (ui/ui.cpp).
constexpr int kMinIntervalMs = 100;
constexpr int kMaxIntervalMs = 10000;

// Swap totals for one snapshot, in MiB (<0 = unavailable). Prefers the
// /proc/meminfo aggregate (SwapTotal/SwapFree — the kernel's authoritative
// view, zram included); falls back to summing /proc/swaps rows when meminfo
// lacks the swap fields.
std::pair<float, float> SwapTotalsMiB(const om::MemSnapshot& m) {
  const om::MemInfo& info = m.info;
  if (info.swap_total_kb.has_value()) {
    const float total = static_cast<float>(*info.swap_total_kb / 1024.0);
    float used = -1.0f;
    if (info.swap_free_kb.has_value()) {
      const std::uint64_t used_kb =
          (*info.swap_total_kb >= *info.swap_free_kb)
              ? (*info.swap_total_kb - *info.swap_free_kb)
              : 0;
      used = static_cast<float>(used_kb / 1024.0);
    }
    return {total, used};
  }
  if (!m.swaps.empty()) {
    std::uint64_t total = 0;
    std::uint64_t used = 0;
    bool any_size = false;
    for (const om::SwapEntry& e : m.swaps) {
      if (e.size_kb.has_value()) {
        total += *e.size_kb;
        any_size = true;
      }
      if (e.used_kb.has_value()) used += *e.used_kb;
    }
    if (any_size) {
      return {static_cast<float>(total / 1024.0),
              static_cast<float>(used / 1024.0)};
    }
  }
  return {-1.0f, -1.0f};
}

// The one CoreDataSource the app owns (created in OmUiInit) registers itself
// here; the NativeActivity-thread hooks in app/sampler_hooks.cpp reach it
// through GetActiveCoreDataSource(). "Most recently constructed" is the
// active one; destruction unregisters only if still active.
std::atomic<CoreDataSource*> g_active_core_data_source{nullptr};

}  // namespace

// --- App-shell lifecycle registry -----------------------------------------

void SetActiveCoreDataSource(CoreDataSource* source) noexcept {
  g_active_core_data_source.store(source, std::memory_order_release);
}

CoreDataSource* GetActiveCoreDataSource() noexcept {
  return g_active_core_data_source.load(std::memory_order_acquire);
}

// --- Construction / destruction --------------------------------------------

CoreDataSource::CoreDataSource(om::ProcfsRoot root, int refresh_interval_ms)
    : root_(std::move(root)),
      sampler_(root_),
      proc_scanner_(root_),
      instance_gen_(
          g_next_instance_gen.fetch_add(1, std::memory_order_relaxed) + 1),
      refresh_interval_ms_(
          std::clamp(refresh_interval_ms, kMinIntervalMs, kMaxIntervalMs)) {
  SetActiveCoreDataSource(this);
}

CoreDataSource::~CoreDataSource() {
  {
    std::lock_guard<std::mutex> lk(run_mutex_);
    stopping_ = true;
  }
  run_cv_.notify_all();
  // The thread finishes at most one in-flight sampling cycle, then exits.
  if (thread_.joinable()) thread_.join();
  if (GetActiveCoreDataSource() == this) SetActiveCoreDataSource(nullptr);
}

// --- IDataSource (frozen contract, including NET) ---------------------------

int CoreDataSource::CoreCount() const {
  const std::shared_ptr<const Published> view = CurrentView();
  return view ? view->core_count : 0;
}

void CoreDataSource::Update(float dt_seconds) {
  // The sampler thread is self-paced (SPEC §5): the frame delta does not
  // drive sampling, so this is a near no-op by design. It (a) makes sure the
  // sampler thread is running — the first rendered frame starts it — and
  // (b) latches this frame's view: every getter on this thread returns views
  // into this one publication until the next Update().
  (void)dt_seconds;
  EnsureStarted();
  std::lock_guard<std::mutex> lk(pub_mutex_);
  t_frame_latch.gen = instance_gen_;
  t_frame_latch.pub = published_;
}

om::ui::CpuSample CoreDataSource::GetCpu() {
  const std::shared_ptr<const Published> view = CurrentView();
  om::ui::CpuSample s;
  if (!view) {
    // No publication yet: everything unavailable (SPEC §7 — never fabricate;
    // note the struct defaults are 0, which would render as a fake "0%").
    s.total_percent = -1.0f;
    s.load_1 = s.load_5 = s.load_15 = -1.0f;
  } else {
    s = view->cpu;
  }
#if defined(__ANDROID__)
  // Issue #8 diagnostics: what the render thread actually receives. The
  // render loop calls this every frame, so log only on change.
  static thread_local float last_total = -12345.0f;
  static thread_local std::size_t last_cores = static_cast<std::size_t>(-1);
  if (s.total_percent != last_total ||
      s.per_core_percent.size() != last_cores) {
    last_total = s.total_percent;
    last_cores = s.per_core_percent.size();
    __android_log_print(
        ANDROID_LOG_WARN, kDiagTag,
        "diag: GetCpu: view=%s total_percent=%.2f per_core=%zu load_1=%.2f",
        view ? "published" : "none", s.total_percent,
        s.per_core_percent.size(), s.load_1);
  }
#endif
  return s;
}

om::ui::MemSample CoreDataSource::GetMem() {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view) {
    om::ui::MemSample s;
    s.total_mib = s.used_mib = s.available_mib = -1.0f;
    s.swap_total_mib = s.swap_used_mib = -1.0f;
    return s;
  }
  return view->mem;
}

std::span<const om::ui::ProcessSample> CoreDataSource::TopProcesses() {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view) return {};
  return std::span<const om::ui::ProcessSample>(view->processes);
}

om::ui::NetSample CoreDataSource::GetNet() {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view) return {};  // empty interfaces; tcp_established = -1
  return view->net;
}

om::ui::GpuSample CoreDataSource::GetGpu() {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view) return {};  // empty device list; busy_percent = -1
  return view->gpu;
}

om::ui::NpuSample CoreDataSource::GetNpu() {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view) return {};  // empty device list
  return view->npu;
}

std::span<const float> CoreDataSource::CpuTotalHistory() {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view) return {};
  return std::span<const float>(view->cpu_total_hist);
}

std::span<const float> CoreDataSource::CpuCoreHistory(int core) {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view || core < 0 ||
      core >= static_cast<int>(view->cpu_core_hist.size())) {
    return {};
  }
  return std::span<const float>(
      view->cpu_core_hist[static_cast<size_t>(core)]);
}

std::span<const float> CoreDataSource::MemUsedHistory() {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view) return {};
  return std::span<const float>(view->mem_used_hist);
}

std::span<const float> CoreDataSource::MemSwapHistory() {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view) return {};
  return std::span<const float>(view->mem_swap_hist);
}

std::span<const float> CoreDataSource::NetRxHistory() {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view) return {};
  return std::span<const float>(view->net_rx_hist);
}

std::span<const float> CoreDataSource::NetTxHistory() {
  const std::shared_ptr<const Published> view = CurrentView();
  if (!view) return {};
  return std::span<const float>(view->net_tx_hist);
}

// --- Lifecycle ----------------------------------------------------------------

void CoreDataSource::Start() { EnsureStarted(); }

void CoreDataSource::EnsureStarted() {
  std::lock_guard<std::mutex> lk(run_mutex_);
  if (started_ || stopping_) return;
  started_ = true;
#if defined(__ANDROID__)
  __android_log_print(
      ANDROID_LOG_WARN, kDiagTag,
      "diag: sampler thread starting: proc=%s sys=%s interval_ms=%d gen=%llu",
      root_.proc.c_str(), root_.sys.c_str(),
      refresh_interval_ms_.load(std::memory_order_relaxed),
      static_cast<unsigned long long>(instance_gen_));
#endif
  thread_ = std::thread([this] { Run(); });
}

void CoreDataSource::Run() {
  std::unique_lock<std::mutex> lk(run_mutex_);
  double last_s = 0.0;
  bool have_last = false;
  bool immediate = true;  // first cycle right away (rates unavailable)

  while (true) {
    if (stopping_) break;
    if (paused_) {
      // Backgrounded: idle until Resume()/destruction. No busy-wait, nothing
      // sampled (SPEC §9 battery).
      run_cv_.wait(lk, [this] { return stopping_ || !paused_; });
      if (stopping_) break;
      // Resume() already dropped the delta baselines; sample immediately with
      // first-tick semantics (rates unavailable for one cycle).
      have_last = false;
      immediate = true;
      continue;
    }
    if (!immediate) {
      const auto interval = std::chrono::milliseconds(
          refresh_interval_ms_.load(std::memory_order_relaxed));
      const auto deadline = std::chrono::steady_clock::now() + interval;
      run_cv_.wait_until(lk, deadline,
                         [this] { return stopping_ || paused_; });
      if (stopping_) break;
      if (paused_) continue;  // loop top handles the pause wait
    }
    immediate = false;

    // Elapsed since the previous cycle drives the rate math. Sample outside
    // run_mutex_ — TickOnce serializes on core_mutex_ instead.
    const double now = om::monotonic_seconds();
    const double elapsed = have_last ? (now - last_s) : 0.0;
    last_s = now;
    have_last = true;
    lk.unlock();
    TickOnce(elapsed);
    lk.lock();
  }
}

void CoreDataSource::Pause() {
  {
    std::lock_guard<std::mutex> lk(run_mutex_);
    if (paused_ || stopping_) return;
    paused_ = true;
  }
  run_cv_.notify_all();
  // Baselines are NOT dropped here: an in-flight cycle may still complete
  // (drain). Resume() resets them synchronously before waking the thread, so
  // the first post-resume cycle can never use a stale baseline.
}

void CoreDataSource::Resume() {
  // Drop all delta baselines first (serialized against TickOnce via
  // core_mutex_): rates report "unavailable" until the next full interval —
  // the same first-tick semantics the delta engines implement. Doing this
  // before waking the thread guarantees correct ordering.
  ResetSamplingState();
  {
    std::lock_guard<std::mutex> lk(run_mutex_);
    if (stopping_) return;
    paused_ = false;
  }
  run_cv_.notify_all();
}

bool CoreDataSource::IsPaused() const {
  std::lock_guard<std::mutex> lk(run_mutex_);
  return paused_;
}

void CoreDataSource::SetRefreshIntervalMs(int ms) noexcept {
  // Takes effect from the next wait cycle: the sampler thread re-reads the
  // interval when it computes its next deadline (at most one old interval
  // away). No wakeup needed — nothing is lost by not interrupting early.
  refresh_interval_ms_.store(std::clamp(ms, kMinIntervalMs, kMaxIntervalMs),
                             std::memory_order_relaxed);
}

int CoreDataSource::RefreshIntervalMs() const noexcept {
  return refresh_interval_ms_.load(std::memory_order_relaxed);
}

void CoreDataSource::SetIncludeLoopback(bool include) noexcept {
  include_loopback_.store(include, std::memory_order_relaxed);
}

bool CoreDataSource::IncludeLoopback() const noexcept {
  return include_loopback_.load(std::memory_order_relaxed);
}

std::uint64_t CoreDataSource::PublishedSequence() const {
  return publish_seq_.load(std::memory_order_acquire);
}

void CoreDataSource::ResetSamplingState() {
  std::lock_guard<std::mutex> lk(core_mutex_);
  sampler_.reset_delta();
  net_engine_.reset();
#if defined(__ANDROID__)
  prev_net_traffic_totals_.reset(); // TrafficStats baseline: first-tick semantics
#endif
  proc_scanner_.reset();
}

std::shared_ptr<const Published> CoreDataSource::CurrentView() const {
  // Fast path: this thread already latched this instance's view (set by
  // Update()/TickOnce() or an earlier getter). The latch is thread-local,
  // so reading it needs no lock — getters stay lock-free in steady state.
  if (t_frame_latch.gen == instance_gen_) return t_frame_latch.pub;
  // Stale latch from another instance (or empty): (re)latch this
  // instance's newest publication under the handoff mutex. A null pub pins
  // nothing and retries on the next call.
  std::lock_guard<std::mutex> lk(pub_mutex_);
  t_frame_latch.gen = instance_gen_;
  t_frame_latch.pub = published_;
  return t_frame_latch.pub;
}

void CoreDataSource::TickOnce(double elapsed_s) {
  std::shared_ptr<const Published> out;
  {
    std::lock_guard<std::mutex> lk(core_mutex_);
    auto pub = std::make_shared<Published>();
    pub->sequence =
        publish_seq_.fetch_add(1, std::memory_order_relaxed) + 1;

    const om::Snapshot& snap = sampler_.tick(elapsed_s);
    pub->timestamp_s = snap.timestamp_s;

#if defined(__ANDROID__)
    if (pub->sequence == 1) DiagLogCandidateSources();  // issue #8, one-shot
#endif

    MapCpu(*pub, snap);
    MapMem(*pub, snap);
    MapNet(*pub, elapsed_s);
    MapProcs(*pub, elapsed_s);
    MapGpu(*pub);   // feat/gpu-npu-base: probe-driven, no delta state
    MapNpu(*pub);
    LinearizeHistories(*pub);

#if defined(__ANDROID__)
    // Issue #8 diagnostics: one line per sampling cycle — what the CPU
    // branch of this tick produced (core_count / total) and how much other
    // data rode along in the same publication.
    __android_log_print(
        ANDROID_LOG_WARN, kDiagTag,
        "diag: tick seq=%llu elapsed=%.3f core_count=%d total_pct=%.2f "
        "load1=%.2f procs=%zu mem_total_mib=%.0f hist=%zu",
        static_cast<unsigned long long>(pub->sequence), elapsed_s,
        pub->core_count, pub->cpu.total_percent, pub->cpu.load_1,
        pub->processes.size(), pub->mem.total_mib, pub->cpu_total_hist.size());
#endif

    out = std::move(pub);
  }
  {
    std::lock_guard<std::mutex> lk(pub_mutex_);
    published_ = std::move(out);
    // Advance this thread's view to the publication it just produced, so
    // sequential tick-then-read driving (tests, headless) sees fresh data.
    t_frame_latch.gen = instance_gen_;
    t_frame_latch.pub = published_;
  }
}

// --- Mapping (all run under core_mutex_, from TickOnce) ----------------------

void CoreDataSource::MapCpu(Published& pub, const om::Snapshot& snap) const {
  const om::CpuSnapshot& c = snap.cpu;

  // Per-core current values (nullopt -> -1 = unavailable). core_count is 0
  // on the first tick: the delta engine has no baseline yet, so there is no
  // per-core data to align.
  pub.core_count = static_cast<int>(c.core_busy_pct.size());
  pub.per_core.resize(c.core_busy_pct.size());
  for (size_t i = 0; i < c.core_busy_pct.size(); ++i) {
    const std::optional<double>& v = c.core_busy_pct[i];
    pub.per_core[i] = v.has_value() ? static_cast<float>(*v) : -1.0f;
  }
  pub.cpu.per_core_percent = std::span<const float>(pub.per_core);

  pub.cpu.total_percent =
      c.total_busy_pct.has_value() ? static_cast<float>(*c.total_busy_pct)
                                   : -1.0f;

  if (c.loadavg.has_value()) {
    pub.cpu.load_1 = static_cast<float>(c.loadavg->l1);
    pub.cpu.load_5 = static_cast<float>(c.loadavg->l5);
    pub.cpu.load_15 = static_cast<float>(c.loadavg->l15);
  } else {
    pub.cpu.load_1 = pub.cpu.load_5 = pub.cpu.load_15 = -1.0f;
  }

  // Max frequency: highest scaling_max_freq across cpufreq policies (on
  // heterogeneous devices, the peak capability). kHz -> MHz is /1000.
  bool found_freq = false;
  float max_freq_mhz = -1.0f;
  for (const om::CpuFreqPolicy& p : c.cpufreq) {
    if (p.max_freq_khz.has_value()) {
      const float mhz = static_cast<float>(*p.max_freq_khz / 1000.0);
      if (!found_freq || mhz > max_freq_mhz) {
        max_freq_mhz = mhz;
        found_freq = true;
      }
    }
  }
  pub.cpu.max_freq_mhz = found_freq ? max_freq_mhz : -1.0f;

  // Max temperature across the cpu/soc-filtered thermal zones (the Sampler
  // already applied the SPEC §7 filter). A `found` flag keeps negative
  // readings (legitimate on some sensors) distinct from "unavailable".
  bool found_temp = false;
  float max_temp_c = -1.0f;
  for (const om::ThermalZone& z : c.thermal) {
    if (z.temp_celsius.has_value()) {
      const float t = static_cast<float>(*z.temp_celsius);
      if (!found_temp || t > max_temp_c) {
        max_temp_c = t;
        found_temp = true;
      }
    }
  }
  pub.cpu.max_temp_c = found_temp ? max_temp_c : -1.0f;

  // Governor: first non-empty policy governor (v1: single-policy devices;
  // heterogeneous multi-policy shows the first policy's governor).
  for (const om::CpuFreqPolicy& p : c.cpufreq) {
    if (!p.governor.empty()) {
      pub.governor = p.governor;
      break;
    }
  }
  pub.cpu.governor = pub.governor;  // string_view into this publication

  // --- frequency detail (additive 2026-12-20, SPEC §6 frequency meter) -----
  // Reads the cpufreq sysfs tree directly (root_ is injectable): per-core
  // current MHz plus per-cluster summaries (cpuinfo min/max, governor). No
  // tree (or a restricted one — common on emulators) => all sentinels (-1 /
  // empty), never fabricated (SPEC §7). Core-order convention: per_core
  // position i <-> sysfs core id i (/proc/stat lists cpu lines in ascending
  // core-id order, the same numbering as the sysfs cpuN dirs); a core with
  // no cpufreq dir keeps the -1 sentinel.
  const om::cpufreq::Snapshot freq = om::cpufreq::read_snapshot(root_);

  pub.per_core_freq.assign(
      static_cast<size_t>(std::max(0, pub.core_count)), -1.0f);
  for (const om::cpufreq::CoreFreq& f : freq.cores) {
    if (f.core_id >= 0 && f.core_id < pub.core_count) {
      pub.per_core_freq[static_cast<size_t>(f.core_id)] = f.cur_mhz;
    }
  }
  pub.cpu.per_core_freq_mhz = std::span<const float>(pub.per_core_freq);

  // Cluster rows: fill the three storages FIRST (views must point into
  // final locations — no dangling SSO strings across vector reallocation),
  // then build the view rows.
  pub.cluster_policy_names.clear();
  pub.cluster_governors.clear();
  pub.cluster_cpus.clear();
  pub.clusters.clear();
  for (const om::cpufreq::ClusterFreq& c : freq.clusters) {
    pub.cluster_policy_names.push_back(c.policy);
    pub.cluster_governors.push_back(c.governor);
    pub.cluster_cpus.push_back(c.cpus);
  }
  pub.clusters.reserve(pub.cluster_policy_names.size());
  for (size_t i = 0; i < pub.cluster_policy_names.size(); ++i) {
    const om::cpufreq::ClusterFreq& c = freq.clusters[i];
    om::ui::CpuClusterFreq row;
    row.policy = pub.cluster_policy_names[i];
    row.cpus = pub.cluster_cpus[i];
    row.cur_mhz = c.cur_mhz;
    row.scaling_min_mhz = c.scaling_min_mhz;
    row.scaling_max_mhz = c.scaling_max_mhz;
    row.cpuinfo_min_mhz = c.cpuinfo_min_mhz;
    row.cpuinfo_max_mhz = c.cpuinfo_max_mhz;
    row.governor = pub.cluster_governors[i];
    pub.clusters.push_back(row);
  }
  pub.cpu.clusters = std::span<const om::ui::CpuClusterFreq>(pub.clusters);
}

void CoreDataSource::MapMem(Published& pub, const om::Snapshot& snap) const {
  const om::MemSnapshot& m = snap.mem;
  const om::MemInfo& info = m.info;

  pub.mem.total_mib = info.mem_total_kb.has_value()
                           ? static_cast<float>(*info.mem_total_kb / 1024.0)
                           : -1.0f;
  pub.mem.available_mib =
      info.mem_available_kb.has_value()
          ? static_cast<float>(*info.mem_available_kb / 1024.0)
          : -1.0f;
  if (const std::optional<std::uint64_t> used = info.used_kb()) {
    pub.mem.used_mib = static_cast<float>(*used / 1024.0);
  } else {
    pub.mem.used_mib = -1.0f;
  }

  const auto [swap_total, swap_used] = SwapTotalsMiB(m);
  pub.mem.swap_total_mib = swap_total;
  pub.mem.swap_used_mib = swap_used;

  // zram shows up as a swap device on Android (SPEC §7).
  for (const om::SwapEntry& e : m.swaps) {
    if (e.filename.find("zram") != std::string::npos ||
        e.type.find("zram") != std::string::npos) {
      pub.mem.zram_active = true;
      break;
    }
  }
}

void CoreDataSource::MapNet(Published& pub, double elapsed_s) {
#if defined(__ANDROID__)
  // Issue #2 (Android): /proc/net/dev, /sys/class/net and netlink
  // RTM_GETLINK are all SELinux-denied for untrusted_app (measured — see
  // app/jni_net.h), so the procfs path below can never produce data on
  // device. The sanctioned source is android.net.TrafficStats via the
  // pure-C JNI bridge: device-wide totals feed the aggregate history,
  // per-interface rows are best-effort (API 31+). Without the JavaVM
  // handoff the bridge reports unavailable and the tab degrades exactly
  // as before (SPEC §7). The procfs path stays the host/test path.
  MapNetTrafficStats(pub, elapsed_s);
  return;
#endif
  const om::NetDevSample dev =
      om::read_net_dev(root_, include_loopback_.load(std::memory_order_relaxed));
  const om::NetUsage usage = net_engine_.update(dev, elapsed_s);

  // Names first, then the per-interface rows: both vectors are reserved to
  // their exact size and never resized afterwards, so the string_views and
  // the span handed to readers stay valid for the publication's lifetime.
  pub.iface_names.reserve(dev.ifaces.size());
  for (const om::NetIfaceEntry& e : dev.ifaces) {
    pub.iface_names.push_back(e.name);
  }

  pub.ifaces.reserve(dev.ifaces.size());
  double rx_agg = 0.0;
  double tx_agg = 0.0;
  bool rx_any = false;
  bool tx_any = false;
  for (size_t i = 0; i < dev.ifaces.size(); ++i) {
    const om::NetIfaceEntry& e = dev.ifaces[i];
    om::ui::NetIfaceView v;
    v.name = pub.iface_names[i];
    // usage.ifaces is aligned index-for-index with the current sample
    // (NetDeltaEngine preserves order); the name check is defensive. A
    // brand-new or re-appeared interface has no baseline -> unavailable.
    if (i < usage.ifaces.size() && usage.ifaces[i].name == e.name) {
      if (usage.ifaces[i].rx_bytes_per_s.has_value()) {
        v.rx_bps = static_cast<float>(*usage.ifaces[i].rx_bytes_per_s);
        rx_agg += *usage.ifaces[i].rx_bytes_per_s;
        rx_any = true;
      }
      if (usage.ifaces[i].tx_bytes_per_s.has_value()) {
        v.tx_bps = static_cast<float>(*usage.ifaces[i].tx_bytes_per_s);
        tx_agg += *usage.ifaces[i].tx_bytes_per_s;
        tx_any = true;
      }
    }
    v.rx_bytes_total = e.counters.rx_bytes;
    v.tx_bytes_total = e.counters.tx_bytes;
    v.rx_errors = e.counters.rx_errors;
    v.rx_drops = e.counters.rx_drops;
    v.tx_errors = e.counters.tx_errors;
    v.tx_drops = e.counters.tx_drops;
    pub.ifaces.push_back(v);
  }
  pub.net.interfaces = std::span<const om::ui::NetIfaceView>(pub.ifaces);

  const std::optional<std::uint64_t> tcp =
      om::read_net_tcp_established(root_);
  pub.net.tcp_established =
      tcp.has_value()
          ? static_cast<int>(
                std::min<std::uint64_t>(*tcp,
                                        static_cast<std::uint64_t>(INT_MAX)))
          : -1;

  // Aggregate history samples: the sum of the per-interface rates measured
  // this tick. A tick where no interface has a rate yet (first tick) reports
  // -1, consistent with the scalar "unavailable" convention.
  net_rx_ring_.push(rx_any ? static_cast<float>(rx_agg) : -1.0f);
  net_tx_ring_.push(tx_any ? static_cast<float>(tx_agg) : -1.0f);
}

#if defined(__ANDROID__)
void CoreDataSource::MapNetTrafficStats(Published& pub, double elapsed_s) {
  // Device-wide aggregate (the NET tab's graph + headline): TrafficStats
  // cumulative totals since boot -> deltas -> B/s, the same rate semantics
  // the procfs path uses (om::counter_rate via NetTrafficRateBetween).
  // First tick has no baseline -> unavailable (-1), exactly like every
  // other delta engine here. The totals include every interface, loopback
  // included — TrafficStats offers no way to exclude it, and the platform
  // total is the honest number (SPEC §7: never fabricate).
  const om::app::NetTrafficTotals cur = om::app::ReadNetTrafficTotals();
  const om::app::NetTrafficRates agg =
      om::app::NetTrafficRateBetween(prev_net_traffic_totals_, cur, elapsed_s);
  prev_net_traffic_totals_ = cur;
  net_rx_ring_.push(agg.rx_bytes_per_s.has_value()
                        ? static_cast<float>(*agg.rx_bytes_per_s)
                        : -1.0f);
  net_tx_ring_.push(agg.tx_bytes_per_s.has_value()
                        ? static_cast<float>(*agg.tx_bytes_per_s)
                        : -1.0f);

  // Per-interface rows: best-effort (API 31+ names + counters). An empty
  // list is the honest "no rows" state — the tab then shows the device-wide
  // aggregate only. Rates come from the existing delta engine: the
  // TrafficStats totals are fed through a synthesized sample so the
  // name-matching / first-tick / counter-reset semantics are exactly the
  // tested procfs ones (NetDeltaEngine matches by name, preserving order).
  const std::vector<om::app::NetIfaceTraffic> ifaces =
      om::app::ReadNetIfaceTraffic();
  const bool include_lo = include_loopback_.load(std::memory_order_relaxed);
  om::NetDevSample dev; // synthesized; non-byte counters stay zero
  for (const om::app::NetIfaceTraffic& t : ifaces) {
    // The frozen NetIfaceView cannot represent an unknown cumulative
    // total (a 0 would render as a fabricated "0 B"), so a half-read
    // interface is skipped rather than partially rendered (SPEC §7).
    if (!t.rx_bytes.has_value() || !t.tx_bytes.has_value()) continue;
    if (!include_lo && om::is_loopback_iface(t.name)) continue;
    om::NetIfaceEntry e;
    e.name = t.name;
    e.counters.rx_bytes = *t.rx_bytes;
    e.counters.tx_bytes = *t.tx_bytes;
    dev.ifaces.push_back(std::move(e));
  }
  dev.ok = !dev.ifaces.empty();
  const om::NetUsage usage = net_engine_.update(dev, elapsed_s);

  // Row mapping mirrors MapNet's procfs path (frozen view shapes): names
  // first, then views; usage.ifaces is aligned index-for-index with the
  // current sample. TrafficStats exposes no per-iface errors/drops; the
  // frozen view's zero defaults keep those rows quiet (the tab draws the
  // err/drop line only when something actually happened).
  pub.iface_names.reserve(dev.ifaces.size());
  for (const om::NetIfaceEntry& e : dev.ifaces) {
    pub.iface_names.push_back(e.name);
  }
  pub.ifaces.reserve(dev.ifaces.size());
  for (size_t i = 0; i < dev.ifaces.size(); ++i) {
    const om::NetIfaceEntry& e = dev.ifaces[i];
    om::ui::NetIfaceView v;
    v.name = pub.iface_names[i];
    if (i < usage.ifaces.size() && usage.ifaces[i].name == e.name) {
      if (usage.ifaces[i].rx_bytes_per_s.has_value()) {
        v.rx_bps = static_cast<float>(*usage.ifaces[i].rx_bytes_per_s);
      }
      if (usage.ifaces[i].tx_bytes_per_s.has_value()) {
        v.tx_bps = static_cast<float>(*usage.ifaces[i].tx_bytes_per_s);
      }
    }
    v.rx_bytes_total = e.counters.rx_bytes;
    v.tx_bytes_total = e.counters.tx_bytes;
    pub.ifaces.push_back(v);
  }
  pub.net.interfaces = std::span<const om::ui::NetIfaceView>(pub.ifaces);

  // TCP established: /proc/net/tcp is SELinux-denied on Android too, so
  // this reads as unavailable (-1 -> "-") in practice. Kept so the count
  // reappears for free if a platform ever allows the read.
  const std::optional<std::uint64_t> tcp =
      om::read_net_tcp_established(root_);
  pub.net.tcp_established =
      tcp.has_value()
          ? static_cast<int>(
                std::min<std::uint64_t>(*tcp,
                                        static_cast<std::uint64_t>(INT_MAX)))
          : -1;
}
#endif // defined(__ANDROID__)

void CoreDataSource::MapProcs(Published& pub, double elapsed_s) {
  std::vector<om::ProcessRow> rows = proc_scanner_.scan(elapsed_s);
  om::sort_processes_by_cpu(rows);  // desc; unavailable last; pid tie-break

  pub.proc_names.reserve(rows.size());
  pub.proc_states.reserve(rows.size());
  for (const om::ProcessRow& r : rows) {
    pub.proc_names.push_back(r.name);
    pub.proc_states.push_back(r.state);
  }

  pub.processes.reserve(rows.size());
  for (size_t i = 0; i < rows.size(); ++i) {
    const om::ProcessRow& r = rows[i];
    om::ui::ProcessSample s;
    // Pids fit in int on every supported platform (Android pid_max <= 2^22);
    // saturate defensively rather than wrap.
    s.pid = static_cast<int>(
        std::min<std::uint64_t>(r.pid,
                                static_cast<std::uint64_t>(INT_MAX)));
    s.name = pub.proc_names[i];
    s.state = pub.proc_states[i];
    s.cpu_percent =
        r.cpu_pct.has_value() ? static_cast<float>(*r.cpu_pct) : -1.0f;
    s.rss_mib =
        r.rss_kb.has_value() ? static_cast<float>(*r.rss_kb / 1024.0) : -1.0f;
    s.threads = r.threads;
    s.uid = r.uid.has_value() ? static_cast<int>(*r.uid) : -1;
    pub.processes.push_back(s);
  }
}

namespace {

// Raw devfreq/kgsl frequency -> MHz via the core unit heuristic; missing or
// implausible -> -1 (unavailable, SPEC §7 — never a fabricated number).
float DevfreqMhzOrUnavailable(std::optional<std::uint64_t> raw) {
  if (!raw.has_value()) return -1.0f;
  const std::optional<float> mhz = om::devfreq_raw_to_mhz(*raw);
  return mhz.has_value() ? *mhz : -1.0f;
}

// Fill one classified devfreq bucket (GPU or NPU) of a fresh Published:
// storage strings first, then the views whose string_views point into them
// (the pub-owns-storage convention MapProcs/MapNet already use). Entries of
// other classes are skipped — an "other"-classified device is never shown as
// GPU/NPU (core/gpu_npu.h documents the classification heuristic).
void MapDevfreqBucket(const om::GpuNpuScan& scan, om::DevfreqClass klass,
                      std::vector<std::string>& names,
                      std::vector<std::string>& kinds,
                      std::vector<std::string>& govs,
                      std::vector<om::ui::DevfreqDeviceView>& out) {
  for (const om::DevfreqEntry& e : scan.entries) {
    if (e.klass != klass) continue;
    names.push_back(e.name);
    kinds.push_back(std::string(om::devfreq_class_name(e.klass)));
    govs.push_back(e.governor);
    om::ui::DevfreqDeviceView v;
    v.name = names.back();
    v.kind = kinds.back();
    v.cur_freq_mhz = DevfreqMhzOrUnavailable(e.cur_freq_raw);
    v.min_freq_mhz = DevfreqMhzOrUnavailable(e.min_freq_raw);
    v.max_freq_mhz = DevfreqMhzOrUnavailable(e.max_freq_raw);
    v.load_percent = e.load_percent.has_value()
                         ? static_cast<float>(*e.load_percent)
                         : -1.0f;
    v.transition_count = e.transition_count.value_or(0);
    v.has_transition_count = e.transition_count.has_value();
    v.governor = govs.back();
    out.push_back(v);
  }
}

}  // namespace

void CoreDataSource::MapGpu(Published& pub) const {
  // Probe-driven scan each cycle: cheap (a handful of sysfs directories and
  // small virtual files — MapProcs' /proc walk dominates the tick), no delta
  // state. Everything is optional; missing nodes stay -1/empty (SPEC §7).
  const om::GpuNpuScan scan = om::read_gpu_npu(root_);

  MapDevfreqBucket(scan, om::DevfreqClass::Gpu, pub.gpu_dev_names,
                   pub.gpu_dev_kinds, pub.gpu_dev_govs, pub.gpu_devices);

  for (const om::GpuProcMem& pm : scan.vendor.proc_mem) {
    pub.gpu_proc_mem.push_back(
        om::ui::GpuProcMemView{.pid = pm.pid, .mem_bytes = pm.mem_bytes});
  }

  pub.gpu.devices = pub.gpu_devices;
  pub.gpu.proc_mem = pub.gpu_proc_mem;
  pub.gpu.busy_percent = scan.vendor.busy_percent.has_value()
                             ? static_cast<float>(*scan.vendor.busy_percent)
                             : -1.0f;
  // Adreno kgsl gpu_frequency: fallback frequency when the devfreq class
  // does not expose the GPU (same Hz/kHz unit caveat as devfreq).
  pub.gpu.kgsl_freq_mhz = DevfreqMhzOrUnavailable(scan.vendor.gpu_freq_raw);
}

void CoreDataSource::MapNpu(Published& pub) const {
  // Same scan as MapGpu (a second cheap pass; the two tabs stay independent).
  // There is no public kernel NPU compute-statistics interface — an NPU that
  // exposes no devfreq entry simply yields an empty device list, the honest
  // state the NPU tab explains.
  const om::GpuNpuScan scan = om::read_gpu_npu(root_);

  MapDevfreqBucket(scan, om::DevfreqClass::Npu, pub.npu_dev_names,
                   pub.npu_dev_kinds, pub.npu_dev_govs, pub.npu_devices);

  pub.npu.devices = pub.npu_devices;
}

void CoreDataSource::LinearizeHistories(Published& pub) const {
  const om::SnapshotRing& ring = sampler_.history();
  const size_t n = ring.size();

  // CPU total busy% (first tick: -1 = unavailable).
  pub.cpu_total_hist.reserve(n);
  for (const om::Snapshot& s : ring) {
    pub.cpu_total_hist.push_back(
        s.cpu.total_busy_pct.has_value()
            ? static_cast<float>(*s.cpu.total_busy_pct)
            : -1.0f);
  }

  // Per-core matrix [core][sample]: column c takes core_busy_pct[c] from
  // each snapshot (-1 when that snapshot has no value for core c). Core
  // order is each snapshot's own core order — stable across ticks unless
  // cores are hotplugged.
  pub.cpu_core_hist.assign(static_cast<size_t>(pub.core_count), {});
  for (std::vector<float>& col : pub.cpu_core_hist) col.reserve(n);
  for (size_t c = 0; c < pub.cpu_core_hist.size(); ++c) {
    for (const om::Snapshot& s : ring) {
      const std::vector<std::optional<double>>& v = s.cpu.core_busy_pct;
      float x = -1.0f;
      if (c < v.size() && v[c].has_value()) x = static_cast<float>(*v[c]);
      pub.cpu_core_hist[c].push_back(x);
    }
  }

  // Memory used / swap used percent per snapshot (issue #9: the MEM tab
  // graph is labelled "%" — ui/tabs/tab_mem.cpp — and the placeholder data
  // source has always published percent; publishing raw MiB here made the
  // filled RAM series overshoot the 0-100 axis and render as a solid
  // full-height block). Used = MemTotal - MemAvailable (SPEC §7), as a
  // percent of MemTotal. Swap: used/total percent; 0% when no swap device
  // exists (SwapTotal == 0 — nothing can be swapped); -1 when either
  // operand is unavailable (never fabricate).
  pub.mem_used_hist.reserve(n);
  pub.mem_swap_hist.reserve(n);
  for (const om::Snapshot& s : ring) {
    const om::MemInfo& info = s.mem.info;
    if (const std::optional<std::uint64_t> used = info.used_kb()) {
      if (info.mem_total_kb && *info.mem_total_kb > 0) {
        pub.mem_used_hist.push_back(static_cast<float>(
            static_cast<double>(*used) * 100.0 /
            static_cast<double>(*info.mem_total_kb)));
      } else {
        pub.mem_used_hist.push_back(-1.0f);
      }
    } else {
      pub.mem_used_hist.push_back(-1.0f);
    }
    const auto [swap_total_mib, swap_used_mib] = SwapTotalsMiB(s.mem);
    if (swap_total_mib >= 0.0f && swap_used_mib >= 0.0f) {
      pub.mem_swap_hist.push_back(swap_total_mib > 0.0f
                                      ? static_cast<float>(
                                            swap_used_mib * 100.0f /
                                            swap_total_mib)
                                      : 0.0f);
    } else {
      pub.mem_swap_hist.push_back(-1.0f);
    }
  }

  // NET aggregate rates: the rings already hold one float per tick.
  pub.net_rx_hist.reserve(net_rx_ring_.size());
  for (float f : net_rx_ring_) pub.net_rx_hist.push_back(f);
  pub.net_tx_hist.reserve(net_tx_ring_.size());
  for (float f : net_tx_ring_) pub.net_tx_hist.push_back(f);
}

}  // namespace om::app
