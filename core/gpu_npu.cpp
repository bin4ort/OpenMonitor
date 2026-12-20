// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// GPU/NPU foundation collectors — see core/gpu_npu.h for the scanned
// interfaces and the honesty rules (SPEC §7: every node optional, degrade to
// nullopt/empty, never fabricate).

#include "core/gpu_npu.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/internal.hpp"

namespace om {

namespace {

// ASCII-lowercase containment check (device names are ASCII in practice; the
// heuristic is documented best-effort either way).
bool contains_ci(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) return false;
    if (haystack.size() < needle.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t k = 0; k < needle.size(); ++k) {
            const char h = static_cast<char>(
                std::tolower(static_cast<unsigned char>(haystack[i + k])));
            if (h != needle[k]) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

// Read a sysfs node as a trimmed string. nullopt when missing/unreadable or
// the content is empty after trimming (a zero-size sysfs file is still worth
// attempting — stat size is 0 on most virtual FS).
std::string read_node_text(const std::string& path) {
    auto text = internal::read_file(path);
    if (!text) return {};
    return std::string(internal::trim(*text));
}

// Read a sysfs node as a raw u64 frequency value (strict parse; garbage ->
// nullopt).
std::optional<std::uint64_t> read_u64_node(const std::string& path) {
    const std::string text = read_node_text(path);
    if (text.empty()) return std::nullopt;
    return internal::parse_u64(text);
}

// Read a sysfs node as a finite double, sanity-checked to [lo, hi]; anything
// else (missing, garbage, out of range) is nullopt — an out-of-range value is
// not what the node claims to be, so it is not reported (SPEC §7 honesty).
std::optional<double> read_bounded_double_node(const std::string& path,
                                               double lo, double hi) {
    const std::string text = read_node_text(path);
    if (text.empty()) return std::nullopt;
    const auto v = internal::parse_double(text);
    if (!v || !std::isfinite(*v) || *v < lo || *v > hi) return std::nullopt;
    return v;
}

// trans_stat: the first line is the total state-transition count, followed by
// per-state "<usec> <count>" lines. We report the total only; unparseable
// content degrades to nullopt.
std::optional<std::uint64_t> read_transition_count(const std::string& path) {
    const std::string text = read_node_text(path);
    if (text.empty()) return std::nullopt;
    const auto lines = internal::split_lines(text);
    if (lines.empty()) return std::nullopt;
    const auto tokens = internal::split_ws(lines.front());
    if (tokens.empty()) return std::nullopt;
    return internal::parse_u64(tokens.front());
}

// available_frequencies: space-separated raw frequency values. Individually
// unparseable tokens are skipped (a garbage token must not void the whole
// list); an entirely unparseable node yields an empty vector.
std::vector<std::uint64_t> read_available_freqs(const std::string& path) {
    std::vector<std::uint64_t> out;
    const std::string text = read_node_text(path);
    if (text.empty()) return out;
    for (const std::string& tok : internal::split_ws(text)) {
        if (auto v = internal::parse_u64(tok)) out.push_back(*v);
    }
    return out;
}

// Read one devfreq device directory (class entry or Mali platform child) into
// a DevfreqEntry. `name` is the reported device name; `klass` the assumed
// class. Missing nodes simply stay nullopt/empty.
DevfreqEntry read_devfreq_device(const std::string& dev_dir,
                                 std::string name,
                                 DevfreqClass klass) {
    DevfreqEntry e;
    e.name = std::move(name);
    e.klass = klass;
    e.cur_freq_raw = read_u64_node(dev_dir + "/cur_freq");
    e.min_freq_raw = read_u64_node(dev_dir + "/min_freq");
    e.max_freq_raw = read_u64_node(dev_dir + "/max_freq");
    e.available_freqs_raw = read_available_freqs(dev_dir + "/available_frequencies");
    e.load_percent = read_bounded_double_node(dev_dir + "/cur_load", 0.0, 100.0);
    e.transition_count = read_transition_count(dev_dir + "/trans_stat");
    e.governor = read_node_text(dev_dir + "/governor");
    return e;
}

} // namespace

std::string_view devfreq_class_name(DevfreqClass klass) noexcept {
    switch (klass) {
        case DevfreqClass::Gpu: return "gpu";
        case DevfreqClass::Npu: return "npu";
        case DevfreqClass::Ddr: return "ddr";
        case DevfreqClass::Cpu: return "cpu";
        case DevfreqClass::Other: break;
    }
    return "other";
}

DevfreqClass classify_devfreq_name(std::string_view name) noexcept {
    // Documented heuristic (gpu_npu.h): case-insensitive substring tokens,
    // checked gpu -> npu -> ddr -> cpu so multi-token names resolve
    // deterministically. No match (and the empty name) is Other.
    static constexpr std::string_view kGpuTokens[] = {"gpu", "adreno", "kgsl", "mali", "pvr"};
    static constexpr std::string_view kNpuTokens[] = {"npu", "tpu"};
    static constexpr std::string_view kDdrTokens[] = {"ddr", "dmc", "mem"};
    static constexpr std::string_view kCpuTokens[] = {"cpu"};

    for (const std::string_view tok : kGpuTokens) {
        if (contains_ci(name, tok)) return DevfreqClass::Gpu;
    }
    for (const std::string_view tok : kNpuTokens) {
        if (contains_ci(name, tok)) return DevfreqClass::Npu;
    }
    for (const std::string_view tok : kDdrTokens) {
        if (contains_ci(name, tok)) return DevfreqClass::Ddr;
    }
    for (const std::string_view tok : kCpuTokens) {
        if (contains_ci(name, tok)) return DevfreqClass::Cpu;
    }
    return DevfreqClass::Other;
}

std::optional<float> devfreq_raw_to_mhz(std::uint64_t raw) noexcept {
    // Unit heuristic (gpu_npu.h): >= 5e6 is treated as Hz, smaller as kHz.
    constexpr std::uint64_t kHzThreshold = 5000000ULL;
    const double mhz =
        (raw >= kHzThreshold) ? static_cast<double>(raw) / 1.0e6
                              : static_cast<double>(raw) / 1.0e3;
    // Plausibility band: no real SoC clock is <= 0 or above 10 GHz; anything
    // outside is reported as unavailable rather than a fabricated number.
    if (!(mhz > 0.0) || mhz > 10000.0) return std::nullopt;
    return static_cast<float>(mhz);
}

GpuNpuScan read_gpu_npu(const ProcfsRoot& root) noexcept {
    GpuNpuScan scan;

    // --- generic devfreq class scan ----------------------------------------
    const std::string devfreq_base = root.sys_path("class/devfreq");
    if (internal::path_is_dir(devfreq_base)) {
        scan.devfreq_present = true;
        for (const std::string& name : internal::list_dir(devfreq_base)) {
            const std::string dev_dir = devfreq_base + "/" + name;
            if (!internal::path_is_dir(dev_dir)) continue; // files/odd entries: skip
            scan.entries.push_back(read_devfreq_device(dev_dir, name,
                                                       classify_devfreq_name(name)));
        }
    }

    // --- Adreno kgsl vendor probe -------------------------------------------
    const std::string kgsl_base = root.sys_path("class/kgsl/kgsl");
    if (internal::path_is_dir(kgsl_base)) {
        GpuVendorInfo& v = scan.vendor;
        v.kgsl_present = true;
        v.busy_percent = read_bounded_double_node(kgsl_base + "/gpu_busy_percentage",
                                                  0.0, 100.0);
        v.gpu_freq_raw = read_u64_node(kgsl_base + "/gpu_frequency");
        // proc/<pid>/mem: numeric pid directories only; unreadable/missing mem
        // (other UIDs are EPERM for an unprivileged app) degrades to skipped.
        for (const std::string& pid_name : internal::list_dir(kgsl_base + "/proc")) {
            if (!internal::all_digits(pid_name)) continue;
            const auto pid = internal::parse_u64(pid_name);
            if (!pid) continue;
            const auto mem = read_u64_node(kgsl_base + "/proc/" + pid_name + "/mem");
            if (mem) v.proc_mem.push_back(GpuProcMem{.pid = *pid, .mem_bytes = *mem});
        }
        std::sort(v.proc_mem.begin(), v.proc_mem.end(),
                  [](const GpuProcMem& a, const GpuProcMem& b) {
                      return a.mem_bytes > b.mem_bytes;
                  });
    }

    // --- Mali platform fallback ----------------------------------------------
    // Record mali presence always; harvest devfreq children ONLY when the
    // class scan exposed no GPU device — otherwise the same device (the class
    // entry is a symlink to the platform devfreq dir) would be double-counted.
    // Scan both /sys/devices/platform/*mali* and the common ARM nesting
    // /sys/devices/platform/soc/*mali* (most kernels put Mali under soc).
    const bool class_has_gpu = std::any_of(
        scan.entries.begin(), scan.entries.end(), [](const DevfreqEntry& e) {
            return e.klass == DevfreqClass::Gpu;
        });
    const std::string platform_base = root.sys_path("devices/platform");
    for (const std::string& base : {platform_base, platform_base + "/soc"}) {
        for (const std::string& plat : internal::list_dir(base)) {
            if (!contains_ci(plat, "mali")) continue;
            scan.vendor.mali_present = true;
            if (class_has_gpu) continue;
            const std::string plat_dir = base + "/" + plat;
            const std::string mali_devfreq = plat_dir + "/devfreq";
            if (!internal::path_is_dir(mali_devfreq)) continue;
            for (const std::string& child : internal::list_dir(mali_devfreq)) {
                const std::string child_dir = mali_devfreq + "/" + child;
                if (!internal::path_is_dir(child_dir)) continue;
                // Prefix with the platform device so the row is self-describing.
                scan.entries.push_back(read_devfreq_device(
                    child_dir, plat + ":" + child, DevfreqClass::Gpu));
            }
        }
    }

    return scan;
}

} // namespace om
