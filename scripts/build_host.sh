#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# Host build + unit tests (no device needed). Usage: scripts/build_host.sh
set -euo pipefail
cd "$(dirname "$0")/.."
cmake -B build/host -G Ninja -DOM_BUILD_TESTS=ON -DOM_BUILD_UI=ON "${@}"
cmake --build build/host
ctest --test-dir build/host --output-on-failure
