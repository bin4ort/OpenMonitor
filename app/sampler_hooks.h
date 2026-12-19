// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Sampler lifecycle hooks called from the app shell on APP_CMD_PAUSE /
// APP_CMD_RESUME (SPEC §4.1, §5, §9).
//
// These reach the app's single CoreDataSource (created in OmUiInit,
// registered via SetActiveCoreDataSource) and pause/resume its sampler
// thread. Cheap and thread-safe: they run on the NativeActivity worker
// thread (android_main), not the render thread. No-ops (with a log line)
// when no data source is active, e.g. if UI init failed.
#pragma once

namespace om::app {

// Called on APP_CMD_PAUSE (activity backgrounded): the sampler thread
// drains at most one in-flight cycle, then idles on a condition variable —
// nothing is sampled and no CPU is burned while the app is backgrounded
// (SPEC §9 battery).
void SamplerPause();

// Called on APP_CMD_RESUME (activity foregrounded): restarts sampling with
// fresh delta baselines — rates report "unavailable" until the next full
// interval (the delta engines' first-tick semantics).
void SamplerResume();

} // namespace om::app