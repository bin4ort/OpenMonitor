#!/usr/bin/env bash
# Host build + unit tests (no device needed). Usage: scripts/build_host.sh
set -euo pipefail
cd "$(dirname "$0")/.."
cmake -B build/host -G Ninja -DOM_BUILD_TESTS=ON "${@}"
cmake --build build/host
ctest --test-dir build/host --output-on-failure
