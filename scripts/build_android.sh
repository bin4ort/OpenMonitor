#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# Cross-compile libopenmonitor.so per ABI. Usage: scripts/build_android.sh arm64-v8a armeabi-v7a x86_64
# Requires NDK env var pointing at the pinned NDK root (see docs/VERSIONS.md).
set -euo pipefail
: "${NDK:?Set NDK to your pinned NDK root (see docs/VERSIONS.md)}"
cd "$(dirname "$0")/.."
# NDK r28+ links 16 KB-aligned by DEFAULT for 64-bit ABIs only; 32-bit ABIs
# (armeabi-v7a) stay at 4 KB. Force 16 KB page alignment for every ABI so the
# shipped-.so invariant is uniform (SPEC.md §3/§9; asserted by
# scripts/verify_apk.sh and the CI/release workflows).
OM_LINK_FLAGS="-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384"
for ABI in "$@"; do
  cmake -B "build/android-${ABI}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI="${ABI}" -DANDROID_PLATFORM=android-26 \
    -DCMAKE_SHARED_LINKER_FLAGS="$OM_LINK_FLAGS" \
    -DOM_BUILD_APP=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo
  cmake --build "build/android-${ABI}"
done
