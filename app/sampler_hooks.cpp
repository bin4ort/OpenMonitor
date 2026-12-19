// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#include "app/sampler_hooks.h"

#include <android/log.h>

#include "app/core_data_source.h"

namespace om::app {

namespace {
constexpr const char* kLogTag = "OpenMonitor";
} // namespace

void SamplerPause() {
    // Runs on the NativeActivity worker thread (android_main), not the
    // render thread. Idle the sampler thread: at most one in-flight cycle
    // completes (drain), then it sleeps on a condition variable — nothing
    // sampled, no busy-wait (SPEC §9 battery).
    if (CoreDataSource* ds = GetActiveCoreDataSource()) {
        ds->Pause();
        __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "sampler paused");
    } else {
        __android_log_print(ANDROID_LOG_DEBUG, kLogTag,
                            "sampler pause: no active data source");
    }
}

void SamplerResume() {
    // Restart sampling. Resume() drops all delta baselines first, so rates
    // report "unavailable" until the next full interval — the same
    // first-tick semantics the delta engines implement.
    if (CoreDataSource* ds = GetActiveCoreDataSource()) {
        ds->Resume();
        __android_log_print(ANDROID_LOG_DEBUG, kLogTag, "sampler resumed");
    } else {
        __android_log_print(ANDROID_LOG_DEBUG, kLogTag,
                            "sampler resume: no active data source");
    }
}

} // namespace om::app