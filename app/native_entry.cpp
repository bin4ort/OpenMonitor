// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Android app shell: NativeActivity + EGL + GLES3 + Dear ImGui, adapted from
// Dear ImGui's examples/example_android_opengl3 (MIT — third_party/imgui/LICENSE.txt).
//
// Structure:
//   android_main() runs on the NativeActivity worker thread (via
//   android_native_app_glue, compiled from NDK sources — see app/CMakeLists.txt).
//   APP_CMD_INIT_WINDOW/TERM_WINDOW own the EGL context lifecycle; AInputQueue
//   events go to ImGui_ImplAndroid_HandleInputEvent; APP_CMD_PAUSE/RESUME call
//   the sampler pause/resume stubs (app/sampler_hooks.h) that the core
//   workstream will wire to the real sampler thread (SPEC §4.1, §5).
//
// Deliberate deviations from the upstream example:
//   - No JNI soft-keyboard / unicode polling: pure native app (no custom Java
//     activity), and v1 has no text-input widgets. If text input lands, add a
//     small JNI helper + io.WantTextInput handling (SPEC §4.1).
//   - No imgui.ini / imgui.log file I/O: v1 settings are in-memory only (SPEC §6).
//   - Render loop paces redraws to the sampler tick (SPEC §5: "redraw on tick
//     and on input, no busy-wait") instead of spinning at the swap interval.
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/configuration.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android_native_app_glue.h>

#include <dirent.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

#include "imgui.h"
#include "imgui_impl_android.h"
#include "imgui_impl_opengl3.h"

#include "app/battery_source.h"
#include "app/history_logger.h"
#include "app/jni_net.h"
#include "app/notification_delivery.h"
#include "app/sampler_hooks.h"
#include "ui/ui.h"

namespace {

android_app* g_app = nullptr;
EGLDisplay g_egl_display = EGL_NO_DISPLAY;
EGLConfig g_egl_config = nullptr;
EGLSurface g_egl_surface = EGL_NO_SURFACE;
EGLContext g_egl_context = EGL_NO_CONTEXT;
bool g_initialized = false;
om::ui::UiContext g_ui;

constexpr const char* kLogTag = "OpenMonitor";

void LogEglError(const char* what) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "%s failed: EGL error 0x%x", what,
                        eglGetError());
}

// SPEC §4.2/§6: UI scale from display density (dp ~= px * 160 / dpi).
float ComputeUiScale(android_app* app) {
    int density = 160;
    if (app->config != nullptr) density = AConfiguration_getDensity(app->config);
    return om::ui::ComputeUiScale(density);
}

// Navigation-bar inset estimate (bottom-clipping fix). The NDK (r30) exposes
// no WindowInsets C API (verified against the sysroot) and the app is pure
// native — no custom Java activity to bridge WindowInsets — so the app shell
// passes a density-scaled 48 dp constant: the standard 3-button navigation-bar
// height. SPEC's edge-to-edge decision stays open; when it lands, feed the
// real WindowInsets in here instead of this estimate.
float ComputeBottomInsetPx(android_app* app) {
    int density = 160;
    if (app->config != nullptr) density = AConfiguration_getDensity(app->config);
    return 48.0f * static_cast<float>(density) / 160.0f;
}

bool InitEgl(android_app* app) {
    // EGL setup per the upstream example: RGB888 + depth24 window surface,
    // GLES 3 context, bound to the ANativeWindow.
    const EGLint surface_attribs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_BLUE_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_RED_SIZE, 8,
        EGL_DEPTH_SIZE, 24,
        EGL_NONE,
    };
    EGLint major = 0;
    EGLint minor = 0;
    EGLint config_count = 0;
    g_egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_egl_display == EGL_NO_DISPLAY) {
        LogEglError("eglGetDisplay");
        return false;
    }
    if (!eglInitialize(g_egl_display, &major, &minor)) {
        LogEglError("eglInitialize");
        return false;
    }
    if (!eglChooseConfig(g_egl_display, surface_attribs, &g_egl_config, 1, &config_count) ||
        config_count < 1) {
        LogEglError("eglChooseConfig");
        return false;
    }
    // Match the window buffers to the chosen EGL visual (as the example does).
    EGLint native_visual_id = 0;
    eglGetConfigAttrib(g_egl_display, g_egl_config, EGL_NATIVE_VISUAL_ID, &native_visual_id);
    ANativeWindow_setBuffersGeometry(app->window, 0, 0, native_visual_id);

    const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    g_egl_context = eglCreateContext(g_egl_display, g_egl_config, EGL_NO_CONTEXT, context_attribs);
    if (g_egl_context == EGL_NO_CONTEXT) {
        LogEglError("eglCreateContext");
        return false;
    }
    g_egl_surface = eglCreateWindowSurface(g_egl_display, g_egl_config, app->window, nullptr);
    if (g_egl_surface == EGL_NO_SURFACE) {
        LogEglError("eglCreateWindowSurface");
        return false;
    }
    eglSwapInterval(g_egl_display, 1); // pace swaps to vsync
    if (!eglMakeCurrent(g_egl_display, g_egl_surface, g_egl_surface, g_egl_context)) {
        LogEglError("eglMakeCurrent");
        return false;
    }
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "EGL %d.%d initialized, GLES3 context ready",
                        major, minor);
    return true;
}

void ShutdownEgl() {
    if (g_egl_display != EGL_NO_DISPLAY) {
        eglMakeCurrent(g_egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (g_egl_context != EGL_NO_CONTEXT) {
            eglDestroyContext(g_egl_display, g_egl_context);
            g_egl_context = EGL_NO_CONTEXT;
        }
        if (g_egl_surface != EGL_NO_SURFACE) {
            eglDestroySurface(g_egl_display, g_egl_surface);
            g_egl_surface = EGL_NO_SURFACE;
        }
        eglTerminate(g_egl_display);
        g_egl_display = EGL_NO_DISPLAY;
    }
    g_egl_config = nullptr;
}

// One-shot NET capability diagnostic (issue #2 decision support). SELinux
// denies /proc/net/* to untrusted_app, so the NET tab degrades to "no
// interfaces" on modern Android. This logs what the app can actually reach,
// to decide the data source: (A) the current /proc/net/dev source, (B) the
// pure-C++ sysfs candidate /sys/class/net/<if>/statistics/rx_bytes, and
// (C) NETLINK_ROUTE socket reachability. Grep logcat for "NETPROBE".
// NETLINK_ROUTE is a stable kernel ABI number; defined locally to avoid
// pulling <linux/netlink.h> into this translation unit.
#ifndef NETLINK_ROUTE
#define NETLINK_ROUTE 0
#endif

void ProbeNetCapability() {
    static bool done = false;
    if (done) return;
    done = true;
    // (A) /proc/net/dev — the current collector's source (expect denial).
    if (FILE* f = fopen("/proc/net/dev", "re")) {
        char buf[64];
        const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        buf[n] = '\0';
        __android_log_print(ANDROID_LOG_INFO, kLogTag, "NETPROBE /proc/net/dev: OPEN-OK read=%zu", n);
        fclose(f);
    } else {
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "NETPROBE /proc/net/dev: OPEN-FAILED errno=%d (%s)", errno, strerror(errno));
    }
    // (B) sysfs per-interface counters — the pure-C++ candidate.
    if (DIR* d = opendir("/sys/class/net")) {
        char iface[64] = {0};
        struct dirent* ent;
        while ((ent = readdir(d)) != nullptr) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0 ||
                strcmp(ent->d_name, "lo") == 0)
                continue;
            snprintf(iface, sizeof(iface), "%s", ent->d_name);
            break;
        }
        closedir(d);
        if (iface[0] == '\0') {
            __android_log_print(ANDROID_LOG_INFO, kLogTag, "NETPROBE sysfs: dir opened, no non-lo iface");
        } else {
            char path[128];
            snprintf(path, sizeof(path), "/sys/class/net/%s/statistics/rx_bytes", iface);
            if (FILE* f = fopen(path, "re")) {
                char buf[32];
                const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
                buf[n] = '\0';
                __android_log_print(ANDROID_LOG_INFO, kLogTag, "NETPROBE sysfs %s: OPEN-OK value=%s", path, buf);
                fclose(f);
            } else {
                __android_log_print(ANDROID_LOG_INFO, kLogTag,
                                    "NETPROBE sysfs %s: OPEN-FAILED errno=%d (%s)", path, errno, strerror(errno));
            }
        }
    } else {
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "NETPROBE /sys/class/net: OPENDIR-FAILED errno=%d (%s)", errno, strerror(errno));
    }
    // (C) NETLINK_ROUTE socket reachability — the pure-C++, no-file candidate.
    const int s = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (s < 0) {
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "NETPROBE netlink: SOCKET-FAILED errno=%d (%s)", errno, strerror(errno));
    } else {
        __android_log_print(ANDROID_LOG_INFO, kLogTag, "NETPROBE netlink: SOCKET-OK fd=%d", s);
        close(s);
    }
}

void Init(android_app* app) {
    if (g_initialized) return;
    g_app = app;
    ANativeWindow_acquire(app->window);
    if (!InitEgl(app)) {
        ANativeWindow_release(app->window);
        g_app = nullptr;
        return;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // no layout persistence (SPEC §6: in-memory v1)
    io.LogFilename = nullptr; // no imgui.log file I/O
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange; // backend has no cursor support

    ImGui_ImplAndroid_Init(app->window);
    ImGui_ImplOpenGL3_Init("#version 300 es");

    const float ui_scale = ComputeUiScale(app);
    om::ui::OmUiInit(g_ui, ui_scale);
    g_ui.bottom_inset_px = ComputeBottomInsetPx(app);

    // Battery tab (issue #16): hand the framework-provided ANativeActivity
    // to the battery wiring — its `vm` is the sanctioned JNI route on
    // NativeActivity (the library load is a native dlopen, so JNI_OnLoad
    // never runs; see app/battery_source.h). Null-safe inside.
    om::app::InitBattery(app->activity);

    // Notifications (issue #21): hand the sanctioned JNI route to the
    // notification delivery — ANativeActivity::vm + the Activity (which is
    // a Context). Null-safe inside. Rules ship disabled until the user opts
    // in via settings; the evaluation trigger and the in-app alert center
    // land with the settings workstream (follow-up issue).
    om::app::SetNotificationJavaVM(app->activity->vm);
    om::app::SetNotificationContext(app->activity->clazz);

    // 7-day history logger (issue #15): samples CPU/MEM into an app-private
    // append-only log (hourly aggregation, 7-day retention). Idempotent;
    // degrades silently (history off) if the log dir cannot be opened.
    om::app::HistoryLoggerStart();

    // NET TrafficStats bridge (issue #2): hand the sanctioned JNI route
    // (ANativeActivity::vm) to the device-wide traffic bridge. Same
    // dlopen'd-library constraint as battery/notification — JNI_OnLoad never
    // runs for a natively loaded NativeActivity library. Null-safe inside;
    // without it the bridge reports unavailable + the NET tab degrades as before.
    om::app::SetNetTrafficJavaVM(app->activity->vm);

    // One-shot NET capability diagnostic (issue #2 decision support).
    ProbeNetCapability();

    g_initialized = true;
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "initialized (ui_scale=%.2f)", ui_scale);
}

void Shutdown() {
    if (!g_initialized) return;
    om::app::HistoryLoggerStop(); // joins the history sampler thread, closes the log
    om::ui::OmUiShutdown(); // ImPlot context first (needs live ImGui)
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplAndroid_Shutdown();
    ImGui::DestroyContext();
    ShutdownEgl();
    if (g_app != nullptr) {
        ANativeWindow_release(g_app->window);
        g_app = nullptr;
    }
    g_initialized = false;
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "shutdown");
}

void MainLoopStep() {
    if (g_egl_display == EGL_NO_DISPLAY) return;
    ImGuiIO& io = ImGui::GetIO();

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplAndroid_NewFrame();
    ImGui::NewFrame();
    om::ui::OmUiFrame(g_ui, io.DeltaTime);
    ImGui::Render();

    glViewport(0, 0, static_cast<int>(io.DisplaySize.x), static_cast<int>(io.DisplaySize.y));
    const ImVec4 cc = om::ui::ClearColor(g_ui.colors);
    glClearColor(cc.x * cc.w, cc.y * cc.w, cc.z * cc.w, cc.w);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    eglSwapBuffers(g_egl_display, g_egl_surface);
}

void HandleAppCmd(android_app* app, int32_t cmd) {
    switch (cmd) {
        case APP_CMD_INIT_WINDOW:
            if (app->window != nullptr) Init(app);
            break;
        case APP_CMD_TERM_WINDOW:
            Shutdown();
            break;
        case APP_CMD_PAUSE:
            // Sampler lifecycle stubs — the core workstream wires these to the
            // real sampler thread (SPEC §4.1/§5/§9).
            om::app::SamplerPause();
            break;
        case APP_CMD_RESUME:
            om::app::SamplerResume();
            break;
        case APP_CMD_SAVE_STATE:
            break; // nothing persisted in v1 (SPEC §6)
        default:
            break;
    }
}

int32_t HandleInputEvent(android_app* /*app*/, AInputEvent* event) {
    if (ImGui_ImplAndroid_HandleInputEvent(event)) return 1;
    return 0;
}

} // namespace

void android_main(android_app* app) {
    app->onAppCmd = HandleAppCmd;
    app->onInputEvent = HandleInputEvent;

    while (true) {
        int out_events = 0;
        struct android_poll_source* out_data = nullptr;
        // Block until the first window exists; afterwards wake on input or
        // when the next scheduled redraw is due (SPEC §5: redraw on tick and
        // on input — no busy-wait).
        int timeout_ms = g_initialized ? om::ui::OmUiRedrawDelayMs(g_ui) : -1;
        while (ALooper_pollOnce(timeout_ms, nullptr, &out_events, (void**)&out_data) >= 0) {
            if (out_data != nullptr) out_data->process(app, out_data);
            if (app->destroyRequested != 0) {
                // APP_CMD_TERM_WINDOW should already have shut us down; be safe.
                Shutdown();
                return;
            }
            if (g_initialized) MainLoopStep(); // render on input -> touch stays responsive
            timeout_ms = g_initialized ? om::ui::OmUiRedrawDelayMs(g_ui) : -1;
        }
        if (g_initialized) MainLoopStep(); // scheduled redraw (tick)
    }
}