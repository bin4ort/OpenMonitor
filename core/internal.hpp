// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Internal helpers shared by the core collectors. Not part of the public API;
// nothing here is guaranteed stable across commits. Pure POSIX/C++20, no
// Android dependencies (SPEC §4.4).

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace om::internal {

// --- file system (best-effort, never throws) --------------------------------

// Read a whole file. nullopt when the node is missing/unreadable (SPEC §7:
// a missing node means "metric unavailable", never an error/crash).
std::optional<std::string> read_file(const std::string& path);

// List immediate children of a directory (names only, "."/".." excluded).
// Empty when the directory is missing/unreadable.
std::vector<std::string> list_dir(const std::string& path);

// True when `path` exists and is a directory (follows symlinks).
bool path_is_dir(const std::string& path);

// Resolve `path` to an absolute canonical path (follows symlinks). nullopt on
// failure. Used to group cpufreq symlinks by their policy directory.
std::optional<std::string> canonical_path(const std::string& path);

// Component after the final '/' ("" when none).
std::string basename_of(std::string_view path);

// --- parsing (strict, allocation-light, never throws) -----------------------

// Trim whitespace from both ends. Returns a view into `s` (no copy): the
// caller's buffer must outlive the returned view.
std::string_view trim(std::string_view s);

// Split on runs of whitespace; empty tokens are dropped.
std::vector<std::string> split_ws(std::string_view s);

// Split on newlines (a trailing '\r' is tolerated); empty lines are dropped.
std::vector<std::string> split_lines(std::string_view s);

// Unsigned integer: the trimmed token must be entirely ASCII digits.
std::optional<std::uint64_t> parse_u64(std::string_view s);

// Signed integer: optional leading '+'/'-' followed by ASCII digits.
std::optional<std::int64_t> parse_i64(std::string_view s);

// Finite floating-point number; the whole trimmed token must parse.
std::optional<double> parse_double(std::string_view s);

// True when every character of `s` is an ASCII digit and it is non-empty.
bool all_digits(std::string_view s);

}  // namespace om::internal