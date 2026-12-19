// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Sampler lifecycle hooks called from the app shell on APP_CMD_PAUSE /
// APP_CMD_RESUME (SPEC §4.1, §5, §9).
//
// INTEGRATION POINT (core workstream): these are the agreed stub signatures.
// When the real sampler thread lands (core/: om::Sampler), implement them as
// pause/resume of that thread — e.g. SamplerPause() asks the sampler to drain
// and idle so a backgrounded app stops burning battery, SamplerResume()
// restarts it. Keep them cheap and thread-safe: they run on the
// NativeActivity worker thread (android_main), not the render thread.
#pragma once

namespace om::app {

// Called on APP_CMD_PAUSE (activity backgrounded). Stub: no-op.
void SamplerPause();

// Called on APP_CMD_RESUME (activity foregrounded). Stub: no-op.
void SamplerResume();

} // namespace om::app