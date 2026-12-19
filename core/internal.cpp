// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors

#include "internal.hpp"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits.h>

#include <dirent.h>
#include <sys/stat.h>

namespace om::internal {

std::optional<std::string> read_file(const std::string& path) {
  // Use C stdio so a partially-readable /proc node degrades to nullopt rather
  // than throwing. fopen on a directory succeeds on some libc's, so verify
  // with fstat that we actually got a regular-file-like stream.
  FILE* f = std::fopen(path.c_str(), "r");
  if (f == nullptr) return std::nullopt;

  struct stat st {};
  // Reject directories (fopen succeeds on them on Linux but reads fail);
  // accept everything else that fstat confirms, so odd virtual-FS file types
  // on OEM kernels are still attempted.
  const bool not_dir = (::fstat(fileno(f), &st) == 0) ? !S_ISDIR(st.st_mode) : true;
  if (!not_dir) {
    std::fclose(f);
    return std::nullopt;
  }

  std::string out;
  char buf[4096];
  for (;;) {
    errno = 0;
    const std::size_t n = std::fread(buf, 1, sizeof(buf), f);
    if (n > 0) out.append(buf, n);
    if (n < sizeof(buf)) {
      if (std::ferror(f) != 0) {
        std::fclose(f);
        return std::nullopt;
      }
      break;  // EOF
    }
  }
  std::fclose(f);
  return out;
}

std::vector<std::string> list_dir(const std::string& path) {
  std::vector<std::string> out;
  DIR* d = ::opendir(path.c_str());
  if (d == nullptr) return out;
  struct dirent* ent;
  while ((ent = ::readdir(d)) != nullptr) {
    std::string name = ent->d_name;
    if (name == "." || name == "..") continue;
    out.push_back(std::move(name));
  }
  ::closedir(d);
  return out;
}

bool path_is_dir(const std::string& path) {
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0) return false;
  return S_ISDIR(st.st_mode);
}

std::optional<std::string> canonical_path(const std::string& path) {
  // realpath with a caller-supplied buffer avoids the malloc variant.
  char buf[PATH_MAX];
  if (::realpath(path.c_str(), buf) == nullptr) return std::nullopt;
  return std::string(buf);
}

std::string basename_of(std::string_view path) {
  const std::size_t pos = path.find_last_of('/');
  if (pos == std::string_view::npos) return std::string(path);
  return std::string(path.substr(pos + 1));
}

std::string_view trim(std::string_view s) {
  std::size_t b = 0;
  std::size_t e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

std::vector<std::string> split_ws(std::string_view s) {
  std::vector<std::string> out;
  std::size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    const std::size_t start = i;
    while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i > start) out.emplace_back(s.substr(start, i - start));
  }
  return out;
}

std::vector<std::string> split_lines(std::string_view s) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start <= s.size()) {
    std::size_t nl = s.find('\n', start);
    const std::size_t end = (nl == std::string_view::npos) ? s.size() : nl;
    std::string_view line = s.substr(start, end - start);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (!line.empty()) out.emplace_back(line);
    if (nl == std::string_view::npos) break;
    start = nl + 1;
  }
  return out;
}

bool all_digits(std::string_view s) {
  if (s.empty()) return false;
  for (char c : s) {
    if (c < '0' || c > '9') return false;
  }
  return true;
}

std::optional<std::uint64_t> parse_u64(std::string_view s) {
  s = trim(s);
  if (!all_digits(s)) return std::nullopt;
  // Reject overflow explicitly rather than wrapping silently.
  std::uint64_t v = 0;
  for (char c : s) {
    const std::uint64_t d = static_cast<std::uint64_t>(c - '0');
    if (v > (UINT64_MAX - d) / 10) return std::nullopt;
    v = v * 10 + d;
  }
  return v;
}

std::optional<std::int64_t> parse_i64(std::string_view s) {
  s = trim(s);
  if (s.empty()) return std::nullopt;
  bool negative = false;
  std::size_t i = 0;
  if (s[0] == '+' || s[0] == '-') {
    negative = (s[0] == '-');
    i = 1;
  }
  if (i >= s.size()) return std::nullopt;
  for (std::size_t j = i; j < s.size(); ++j) {
    if (s[j] < '0' || s[j] > '9') return std::nullopt;
  }
  std::uint64_t v = 0;
  for (std::size_t j = i; j < s.size(); ++j) {
    const std::uint64_t d = static_cast<std::uint64_t>(s[j] - '0');
    if (v > (static_cast<std::uint64_t>(INT64_MAX) - d) / 10) return std::nullopt;
    v = v * 10 + d;
  }
  if (negative) {
    // INT64_MIN is the one value whose magnitude exceeds INT64_MAX.
    if (v > static_cast<std::uint64_t>(INT64_MAX) + 1) return std::nullopt;
    return -static_cast<std::int64_t>(v);
  }
  return static_cast<std::int64_t>(v);
}

std::optional<double> parse_double(std::string_view s) {
  s = trim(s);
  if (s.empty()) return std::nullopt;
  // strtod accepts "inf"/"nan"/hex-floats and partial tokens; we want a plain
  // finite decimal number with the whole token consumed.
  for (char c : s) {
    if (c == 'x' || c == 'X') return std::nullopt;  // reject hex floats
  }
  char* end = nullptr;
  errno = 0;
  std::string tmp(s);
  const double v = std::strtod(tmp.c_str(), &end);
  if (end == tmp.c_str() || *end != '\0') return std::nullopt;
  if (errno == ERANGE) return std::nullopt;
  if (!(v == v)) return std::nullopt;  // NaN
  if (v > 1e300 || v < -1e300) return std::nullopt;
  return v;
}

}  // namespace om::internal