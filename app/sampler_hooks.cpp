// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "app/sampler_hooks.h"

#include <android/log.h>

namespace om::app {

namespace {
constexpr const char* kLogTag = "OpenMonitor";
} // namespace

void SamplerPause() {
    // Stub: the core sampler thread is not wired yet (see header).
    __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "sampler pause (stub)");
}

void SamplerResume() {
    // Stub: the core sampler thread is not wired yet (see header).
    __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "sampler resume (stub)");
}

} // namespace om::app