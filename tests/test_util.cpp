// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors

#include "test_util.hpp"

#include <doctest/doctest.h>

#include <cstdio>
#include <stdexcept>
#include <string>

namespace testutil {

std::string require_fixture(std::string_view rel) {
  const std::string path = fixture(rel);
  std::string out;
  FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) {
    // Fixtures are committed data; a missing one is a repo/build problem and
    // must fail the test loudly (doctest reports the exception as a failure).
    throw std::runtime_error("missing fixture file: " + path);
  }
  char buf[4096];
  std::size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
  std::fclose(f);
  return out;
}

}  // namespace testutil