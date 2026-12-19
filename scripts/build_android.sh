#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# Cross-compile libopenmonitor.so per ABI. Usage: scripts/build_android.sh arm64-v8a x86_64
# Requires NDK env var pointing at the pinned NDK root (see docs/VERSIONS.md).
set -euo pipefail
: "${NDK:?Set NDK to your pinned NDK root (see docs/VERSIONS.md)}"
cd "$(dirname "$0")/.."
for ABI in "$@"; do
  cmake -B "build/android-${ABI}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI="${ABI}" -DANDROID_PLATFORM=android-26 \
    -DOM_BUILD_APP=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo
  cmake --build "build/android-${ABI}"
done
