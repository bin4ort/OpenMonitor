// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// NativeActivity entry point (scaffold stub). The UI workstream replaces the
// body with real EGL/render-loop wiring; lifecycle + input come as C APIs —
// no Java/Kotlin sources anywhere in this project (SPEC.md section 4.1).
#include <android/native_activity.h>
#include <android/log.h>
#include <jni.h>

extern "C" JNIEXPORT void ANativeActivity_onCreate(ANativeActivity* activity,
                                                   void* /*savedState*/,
                                                   size_t /*savedStateSize*/) {
  __android_log_print(ANDROID_LOG_INFO, "OpenMonitor",
                      "ANativeActivity_onCreate (scaffold stub)");
}
